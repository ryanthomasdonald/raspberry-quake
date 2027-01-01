# Raspberry Quake: development notes

## Where things stand

**Playable on a Pi 4 (verified by the user on hardware).** WinQuake's
software renderer runs 64-bit and C-only on src/platform (DRM/KMS,
evdev, ALSA), from the user's own Quake CD image: video, effects and CD
music on the jack, keyboard and mouse, every video mode 1:1. 800x600
held 60 FPS through E1M1 on Hard (RENDER about 8.5 ms, 35 C at
1500 MHz), so it is the default, at an exact 2x (`RQUAKE_FIT=aspect`).
Defaults since then: WASD, always run, `freelook 1`, mouse speed 4.
The mouse fix (`motion.c`) is verified on a Pi 4 too.

**Also playable on a Pi 5 (tested by the user, 41636fd = main at
5a71d46)**, with the HD renderer. That renderer hasn't run on a Pi 4 yet.

First boot found two bugs (fixed): the launcher didn't load the jack's
driver (snd-bcm2835: Raspberry DOOM's launcher does), and Quake crashed
when no sound output existed (S_Init read shm after SNDDMA_Init failed).

The hardware layer and the Buildroot tree come from Raspberry DOOM
(v1.8.0), where every choice was proven on a Pi 4: kernel and GPU
firmware pins (the silent-jack fix), read-only root, FAT boot partition
written only through `bootrw.h`, quiet boot, the launcher's structure.

### On a Pi boot, check

1. The card boots to Quake's demos at 800x600, 2x (1600x1200) in the
   middle of the screen, with the verbose stats panel (FPS 60).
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
  Each pak is written to a temporary name and renamed into place, and
  `id1/rquake-cd.txt` is written last: the launcher installs again until
  it exists (a power cut between pak0 and pak1 would otherwise leave
  episode 1 only, for good).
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
  in id's svgalib driver. 128 MB hunk by default (`-mem`): 16 bits a
  pixel at 1920x1200.
* **1:1 first.** `RS_FIT_NATIVE` in `scale.c` (factor 1, centred): the
  scaling step reduces to a palette lookup and copy, so the stats measure
  the renderer.

* **2D on a scaled canvas.** id's 2D code assumes a 320x200 screen:
  menus pinned to the top, the intermission at fixed positions, every
  graphic one pixel per pixel. It now lays out on `vid.conwidth` x
  `vid.conheight` (the screen / `draw_scale`), and `draw.c`'s `Draw_Block`
  draws each 2D pixel as a `draw_scale` square. `scr_scale` (saved): 0 =
  auto, the largest factor keeping the canvas at least 320x200. Menus,
  the intermission and the finale are centred on the canvas. `sb_lines`
  stays in 2D rows: the renderer gets `sb_lines * draw_scale`. Costs
  nothing measurable (demo1 at 800x600: 2x no slower than 1x).

* **The web build** (`make -f Makefile.rquake VIDEO=web`, `web/`): the
  platform layer's web backends from Raspberry DOOM (`video_web.c` with
  `rv_resize` and a 4:3 fit at whole multiples of the mode, `audio_web.c`,
  `input_web.c`), `Sys_Frame` driven by `emscripten_set_main_loop`,
  `net_none` (no network play), and `cd_web.c`: the CD audio streamed from
  the disc image with Range requests (one second per request, four ahead)
  into the same mixer at the same -6 dB. The page's controls are exported:
  `_rquake_web_pause(0|1)`, `_rquake_web_stop()` (writes config.cfg),
  `rquake_web_command` (ccall); the module calls `Module.rquakeQuit()` and
  `Module.rquakeError(message)`. Files written are kept in IndexedDB
  (`web/rquake-web.js`; `Module.rquakeRestore()` before `callMain`).
  Checked in headless Chromium: demos, menus, CD streaming, video modes,
  save/stop/reload/load, pause/stop of sound and GL.

* **From the Pi game hub** (`pi-5-pc`, `hub/patches/quake`, where each was
  tried on a Pi 5; ported at its da489b2):
  - **All cores** (`r_jobs.c`): one works out what is seen and queues it,
    all of them draw it in strips of 16 lines. Same picture as on one,
    pixel for pixel. id's globals that drawing functions use as input and
    scratch are `PER_CORE` (thread-local). Whoever reuses what is queued
    (surface cache, a model to be loaded) calls `R_FinishDrawing` first.
    The threads are the scaler's. The browser build has one core.
  - **32-bit colour** (`dot_t`, `vid.h`): a pixel is a colour and its
    brightness, 8 bits each; `vid_dotcolors` has what each of the 65536
    looks like. About a fifth more work on one core than 8 bits.
  - **Wide modes**: `fov` is widened in `SCR_CalcRefdef`; the sky, the
    waves and the particles go by the picture's size (made for
    320x200: they drew explosions as solid blobs at 800x600).
    `config.cfg` has the modes' numbers: new ones go to the end.
  - **The display chip scales** (`drm_chip.h`): only with vsync, unrotated
    and unbuffered; if the driver says no, `scale.c` does it.
  - **Files are written by a thread** (`sys_rquake.c`), whole, under
    another name first. Read one only after `Sys_FinishWrite`.
  - **Kernel** (`board/common/patches/linux`): 1080p is a 4K screen's
    preferred mode; FAT folders stay in memory when the card is made
    read-only after a save.
  - Left out, as they are the hub's own: the case's status (its 0001) and
    `rquake-net` sharing the hub's network (0002).
  - Checked here: with a fixed clock, `vid_colors 8` draws what `main`
    (4fb3cce) drew, but for particles and under water; 1 and 4
    cores the same; 38 maps and 3 demos at 1920x1200 under ASan, a demo
    and a map under TSan, clean. `src/tests/fakedrm.c` is a pretend
    display for the chip: how to use it is in the file.
* **Smooth sky** (`r_smoothsky`, `d_sky.c`). id's layer behind moves 8
  texels a second, in every frame. The clouds in front are carried along
  with it, and another 8 a second come from pasting them onto it anew
  (`R_MakeSky`), a whole texel each time: 8 jumps a second. Now each pixel
  looks both layers up, the clouds with the fraction `R_MakeSky` rounds
  off. Checked: whenever that fraction is 0, 8 times a second, the two
  pictures are the same to the pixel, for 8.8 minutes on two skies (a
  round of the sky takes 8.5); off is the old picture. On a PC, at
  1920x1200 with sky over most of it, 0.4 ms a frame more on four cores.
* **LAN play is id's own** (`net_dgrm.c` over `net_udp.c`, protocol 15,
  UDP 26000; not DOOM's lockstep and lobby: Quake has a server, a browser
  and joining in mid-game). What it needed:
  - The network, from Raspberry DOOM: `/usr/sbin/rquake-net up|down`
    (a link-local address from BusyBox `zcip`, a router's too, no route
    out, no DNS). Quake runs `up` when multiplayer is first used
    (`NET_BringUp`: the Join screen, a search, `connect`, hosting), with
    none of its open files; `rquake-launch` runs `down` after it.
  - Addresses are looked up when needed (`getifaddrs`), not once from the
    host name (127.0.1.1 on our image: servers gave that out and clients
    connected to themselves). Clients use the address an answer came
    from. Searches go to each network's own broadcast address
    (255.255.255.255 needs a default route). A server heard on two
    networks is listed once (its number, after what id's clients read).
  - 64-bit: `net_dgrm.c` declared its own `sockaddr_in` with a `long`
    address, so the ban list saw 0 for everyone: "You have been banned."
    `FIONREAD` into a `long`: now `poll`.
  - Searches wait for a cable (8 s) and an address (20 s). A pulled cable
    is lost packets, not a dead socket; time-out 20 s (id: 300).
  - Packets' lengths are checked. `Q_strncpy` wrote one past the end.
  - Up to 16 players without `-listen`; `maxplayers 1` ends co-op rules.
  - Tests: `sudo scripts/lan-test.py GAMEDIR` (needs a BusyBox with zcip):
    each Quake in a network namespace, on a virtual cable or switch, with
    the image's own rquake-net: by menus only over one cable; four on a
    switch with DHCP; a pulled cable; 10% loss; no game yet. Junk packets
    and fake players at a host under ASan: 73,000 packets, clean. **Not
    fuzzed: a client against a hostile server.**

## Traps already hit (don't repeat them)

* **The view jumped when turning steadily: the kernel, not the engine.**
  The Raspberry Pi's kernel polls a mouse every 16 ms at best
  (`usbhid.mousepoll`, hid-core.c); the screen has a frame every 16.7, so
  now and then one got two reports. Both boards' `cmdline.txt` ask for
  1 ms, and `motion.c` gives each frame an even share. e1m1 on that
  kernel under QEMU, a USB mouse at a steady speed: 1.7 jumps a second
  before, none after. `RQUAKE_MOUSE_POLL_MS=16` with
  `RQUAKE_MOUSE_SMOOTH=0` brings them back, to compare. Not tried: mice
  that report 8000 times a second (evdev's buffer may overflow).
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

* **Defaults go after id's `default.cfg`.** `Cmd_Exec_f` inserts the
  modern layout right after it (WASD, always run, freelook, sensitivity
  4), so a fresh card and Reset to defaults get it, and the player's own
  `config.cfg` still wins. `freelook` (saved) is a cvar of ours: the mouse
  looks as if `+mlook` were held.

## Next

* **Loop clicks in id's own sounds** (heard on the Pi and in the browser
  alike; also in the 1996 game): E1M1's lift, `sound/plats/plat1.wav`,
  loops from sample 10886 to the end its "mark" (LIST) gives, 20010, two
  samples short of the data's own end: the waveform steps 15 -> -3 there
  (a jump of 18 where it moves 2-3), a click every 0.83 s while a lift
  moves. The data's real last samples (0, -3) would loop smoothly.
  medplat1 and train1 jump 12 and 2. Fix in `snd_mem.c` at load time: a
  2-3 ms crossfade of each loop's end into its start (any data; a cvar
  to turn it off).
* Performance in complex scenes at 800x600. The one dip seen so far
  (to about 56 FPS) is repeatable: demo1, the Ogre's grenade from behind
  the columns. Likely the explosion's particles (every particle is a
  z-tested square). Those are drawn in their right size and on all cores
  now: look at that spot again on a Pi 4 (slow-frames.txt says).
* Mission packs (Scourge of Armagon, Dissolution of Eternity: their own
  CDs; `-hipnotic`/`-rogue`).
* The HD renderer on a Pi 4: does it hold 60 FPS at 800x600, and which
  larger sizes does it manage (slow-frames.txt)?
* LAN play on two Pis (only tested on virtual networks so far).
* A boot menu, as Raspberry DOOM's loader (games, mods, settings).
