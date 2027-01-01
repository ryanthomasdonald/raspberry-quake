<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="docs/images/title-dark.png">
    <img src="docs/images/title-light.png" alt="Raspberry Quake" width="100%">
  </picture>
</h1>

A single-purpose firmware image that turns a **Raspberry Pi 4 or Pi 5**
into a Quake machine. There is no desktop, no package manager and no
general-purpose OS: the Pi boots a minimal [Buildroot](https://buildroot.org)
Linux system whose only job is to run Quake fullscreen on the attached
display, from **your own Quake CD**.

The engine is id Software's original WinQuake source release (in
`WinQuake/`), the software renderer, ported to talk directly to the
kernel: DRM/KMS for video, evdev for keyboard and mouse, ALSA for sound.
No X11, Wayland or SDL. The CD's music plays straight from the disc
image. It shares its hardware layer (`src/platform`) and its Buildroot
foundations with its sibling project,
[Raspberry DOOM](https://github.com/ryanthomasdonald/raspberry-doom).

> **Status: playable on a Pi 4 and a Pi 5.** The newest version, with
> widescreen, 32-bit colour and drawing on all cores, is tested on a
> **Pi 5**. On a **Pi 4**, video, sound effects and CD music on the jack,
> keyboard and mouse are verified, and v0.1.0 held 60 FPS at **800x600**,
> the default, shown as an exact 2x (1600x1200) on a 1920x1200 screen; the
> newest version hasn't been tried on one yet. Nor has multiplayer between
> two Pis. The stats overlay is on while performance testing goes on.

## Quick start

You need a Raspberry Pi 4 or Pi 5, a microSD card (4 GB or more), an HDMI
monitor, a USB keyboard and mouse, headphones or speakers for the Pi 4's
3.5 mm jack (the Pi 5 has none: the monitor's, or a USB sound card), and
**a BIN/CUE image of the Quake CD** (the game and its music
tracks: the original id Software CD, v1.06, is what this is built
around).

1. **Build** the SD card image (see [Building](#building-the-sd-card-image)):
   `scripts/build.sh`, then write `output-pi4/images/sdcard.img` to the
   card with Raspberry Pi Imager ("Use custom") or `dd`. For a Pi 5:
   `RQUAKE_BOARD=pi5 scripts/build.sh` and `output-pi5/images/sdcard.img`.
2. **Add your CD**: put the card in your PC, open the `RQUAKEBOOT` drive
   and copy your disc image into its `CD` folder: the `.cue` file and the
   `.bin` file(s) it names.
3. **Play**: put the card in the Pi, connect everything, power on. The
   first start unpacks the game from the CD image (a few seconds), then
   Quake starts its demos. Press `Esc` for the menu. Controls are a
   modern WASD layout with mouse look; see [Controls](#controls).

When you're done, just pull the plug: the root filesystem is read-only,
and the boot partition is only written while a setting or a savegame is
saved (to a temporary file, flushed, then renamed over the old one).

## Your CD, and nothing else

The Quake source code is GPL; the game's data is not, and isn't in this
repository. Everything comes from your own disc image:

* **The game.** The id Software CD keeps Quake inside `RESOURCE.1`, a
  self-extracting LHA archive its DOS installer unpacks. `rquake-cd`
  (`src/cd/`) reads the CUE sheet, the disc's ISO 9660 filesystem and the
  archive, and unpacks `id1/pak0.pak` and `id1/pak1.pak` into the
  `Quake` folder on the card, each checked against the archive's CRC.
  Discs that keep `ID1/PAK0.PAK` as a plain file work too.
* **The music.** The CD's audio tracks (2 to 11, the Nine Inch Nails
  soundtrack) are already 44.1 kHz 16-bit stereo, the sound output's own
  format, so Quake plays them straight from the BIN: no conversion, no
  second copy on the card. Each map asks for its track, as it asked the
  CD-ROM drive in 1996. The CD Music Volume slider sets their level.

Tested with the v1.06 CD image (registered: all four episodes): both
paks come out byte for byte identical to the reference copies.

## Target hardware

| Part    | |
|---------|-|
| Board   | **Raspberry Pi 4 Model B** (any RAM size), or a **Raspberry Pi 5** (its own image) |
| Display | **Any HDMI monitor** (the main target: 1920x1200) |
| Sound   | **The Pi 4's built-in 3.5 mm jack**; or HDMI, or a USB sound card (the Pi 5 has no jack: USB if there is one, else HDMI) |
| Input   | USB keyboard + USB mouse |

## Video modes

Quake draws at any of these resolutions, chosen in **Options > Video
Options** (the choice is saved in `config.cfg`) or with `vid_mode N` in
the console:

| `vid_mode` | Resolution | Pixels |
|---|---|---|
| 0 | 320x200 | 4:3, tall pixels (id's default) |
| 1 | 320x240 | square |
| 2 | 400x300 | square |
| 3 | 512x384 | square |
| 4 | 640x400 | 4:3, tall pixels |
| 5 | 640x480 | square |
| 6 | **800x600** | square (the default: an exact 2x on 1920x1200) |
| 7 | 1024x768 | square |
| 8 | 1280x960 | square |
| 9, 10 | 1440x1080, 1600x1200 | square |
| 11, 13, 15, 17 | 960x540, 1280x720, 1600x900, 1920x1080 | widescreen, on 16:9 screens |
| 12, 14, 16, 18 | 960x600, 1280x800, 1600x1000, 1920x1200 | widescreen, on 16:10 screens |

The menu lists those that fit your screen. **Widescreen shows more at the
sides**, and as much above and below as 4:3 (`fov` means what it does in
4:3). To start in widescreen on a new card, leave `RQUAKE_VIDMODE` in
`rquake.env` empty: half the screen each way, an exact 2x.

**Colors** (`C` in the same menu, or `vid_colors 32` / `8`): "32-bit"
lights id's textures in 16 million colours, without the bands that 256
colours have on dark walls. "Classic (256)" is id's own picture.

**Smooth Sky** (Options, or `r_smoothsky 1` / `0`): the clouds in front
move in every frame, at id's own speed. Off, they move as id drew them, in
small jumps 8 times a second.

Menus, the status bar, the console, messages and the end-of-level screens
are drawn at a whole-number scale on top, centred: 2x at 640x480 and
800x600, 4x at 1280x960 (automatic), and in widescreen and above 1280x960
the size they have on 800x600. Options > Video Options > **Menus & HUD**
(Left/Right), or `scr_scale N` in the console, picks another size (1x is
id's own: small at high resolutions).

How the picture is put on the screen is `RQUAKE_FIT` in `rquake.env`:

* `aspect` (the default): at the screen's full height, 4:3 sizes as 4:3.
  On 1920x1200, **800x600 is an exact 2x** (1600x1200, every game pixel a
  2x2 block), and so is 960x600 over the whole screen; sizes that don't
  fit a whole number of times are smoothed.
* `native`: **1:1**, centred: 800x600 on a 1920x1200 screen is an
  800x600 box in the middle.
* `square`: whole-number square pixels.

The Pi's display chip enlarges the picture, so it costs the CPU nothing
(`RQUAKE_HW_SCALE=0`: the CPU does it). A 4K screen runs at 1080p.

### Finding the resolution cap

The stats overlay (`RQUAKE_STATS=verbose`, on by default) shows the frame
rate, frame times, the CPU's clock, load, temperature and throttling, and
the game's resolution and how it is placed. To measure a mode, open the
console (`` ` ``) and type:

```
vid_vsync 0
vid_mode 6
timedemo demo1
```

`vid_vsync 0` lets the timedemo run as fast as the Pi can draw (with
vsync on it is capped at the screen's refresh rate); the result line
gives frames, seconds and FPS. `vid_vsync 1` puts vsync back.

Quake draws on all four cores (`r_threads 1` in the console: on one, to
compare). In the Pi game hub, this renderer takes 6.7 to 6.9 ms a frame at
**1920x1200 in 32-bit colour on a Pi 5**, of the 16.7 that 60 FPS allow.
It hasn't been measured on a Pi 4 yet: the renderer before it, on one core
at 1.5 GHz, took about 8.5 ms at 800x600.

`Quake/id1/slow-frames.txt` on the card says, for each map and size, how
many frames took longer than that and what the slowest ones were spent on
(`RQUAKE_SLOW_LOG=0` turns it off).

## Controls

A modern layout on top of id's defaults: WASD, always run, and the mouse
always looks (it never walks). Options > Customize controls rebinds any
of them; **Reset to defaults** brings this layout back.

| Action | Keys / mouse |
|--------|--------------|
| Walk forward / back | `W` / `S` (also the arrow keys) |
| Strafe left / right | `A` / `D` |
| Look / turn | the mouse (always: `freelook 1`), or `←` / `→` |
| Fire | left mouse button, or `Ctrl` |
| Jump / swim up | `Space`, right mouse button, `Enter` |
| Swim down | `C` |
| Run | always on (Options > Always Run) |
| Weapons | `1`-`8`, `/` next weapon |
| Menu / console | `Esc` / `` ` `` |
| Quicksave / quickload | `F6` / `F9` |

Mouse speed starts at 4 (id's default was 3). `freelook 0` in the
console gives back id's original mouse, which walks forward and back
unless the mouse-look key is held.

## Multiplayer

Two or more Raspberry Pis (up to 16 players), each with its own screen,
keyboard, mouse and Quake CD image.

**Connect them** with network cables: two Pis with one ordinary cable from
one to the other, or more through a router or switch. There's nothing to
configure. (Ethernet only, no Wi-Fi. A release image's network is off
until you use Multiplayer, and off again once Quake quits.)

* **On one Pi:** Multiplayer > **New Game**, choose the settings
  (deathmatch or co-op, players, frag and time limits, level), then
  **begin game**. The host plays too.
* **On the others:** Multiplayer > **Join a Game** > **Search for local
  games**, then pick the game from the list. The first time, the network
  needs up to about 15 seconds to get an address; the search waits for it.
* **Setup** has your name and colours, and the name your games are listed
  under (`pi-` and four letters of the Pi's Ethernet address, unless you
  change it). All are remembered.
* Players come and go as they like, in the middle of a game too. A player
  whose cable is pulled is dropped after 20 seconds
  (`net_messagetimeout`). If the host quits, the game ends for everyone.
* `T` talks to everyone; `Tab` shows the scores.
* Everyone needs the level that's being played: with the shareware data,
  that's episode 1.

## Settings: `rquake.env`

`rquake.env` on the boot partition is read at every start. The main
settings: `RQUAKE_ARGS` (extra Quake arguments), `RQUAKE_FIT`,
`RQUAKE_VIDMODE` (the mode before `config.cfg` is read), `RQUAKE_STATS`
(`off`, `simple`, `verbose`), `RQUAKE_ROTATE`, `RQUAKE_AUDIO_CARD`
(`Headphones`, `hdmi`, `usb`, `auto`), `RQUAKE_AUDIO_HW_DB`,
`RQUAKE_MODE` (the display's own mode), `RQUAKE_VSYNC`, and
`RQUAKE_MOUSE_POLL_MS` and `RQUAKE_MOUSE_SMOOTH` (the mouse). Each is
explained in the file.

## SD card layout

* **Partition 1 (FAT32, `RQUAKEBOOT`, 2 GB)**: firmware, kernel, device
  trees, `rquake.env`, `CD/` (your disc image) and `Quake/id1/` (the
  game unpacked from it, `config.cfg` and savegames). Readable from any
  PC. 2 GB holds a full CD image with plenty to spare.
* **Partition 2 (ext4)**: the root filesystem, mounted **read-only**.

## Building the SD card image

You need a Linux machine (or WSL2/VM) with the usual
[Buildroot prerequisites](https://buildroot.org/downloads/manual/manual.html#requirement-mandatory)
(`build-essential`, `rsync`, `cpio`, `unzip`, `bc`, `file`, `wget`,
`libssl-dev`, ...).

```bash
scripts/build.sh
```

The first build downloads Buildroot (pinned and hash-checked), a prebuilt
cross toolchain and the Raspberry Pi kernel, then builds everything; later
builds are incremental (`scripts/build.sh rquake-quake-rebuild all` after
changing the engine). The result is `output-pi4/images/sdcard.img`.
Anything in the repository's `CD/` folder (never committed) is copied
onto the card, so a development card can start with the game.

For the Raspberry Pi 5 (the images aren't interchangeable):

```bash
RQUAKE_BOARD=pi5 scripts/build.sh
```

That one lands in `output-pi5/images/sdcard.img`.

This is a **development image**: it has a root login (password `quake`)
on the serial console (GPIO 14/15, 115200 baud), over SSH (Ethernet,
DHCP) and on the panel after Quake quits. Logs: `/tmp/rquake.log` and
`/tmp/rquake-cd.log`. `RQUAKE_RELEASE=1 scripts/build.sh` builds a
release image with none of that (`buildroot/configs/release.fragment`).

### In a browser (the web build)

The same engine also builds for the browser with Emscripten (no SDL, no
emulator; one thread): WebGL2 looks up the colours of the frame
(the picture 4:3, whole multiples of the mode when the window allows),
the Pi's own mixer feeds an AudioWorklet, the keyboard and mouse (Pointer
Lock) arrive as the Pi's key codes, and saves and `config.cfg` are kept in
IndexedDB. The **CD music is the CD's own audio**, streamed from the disc
image on the server a second at a time (HTTP Range requests), as the Pi
plays it from the card. The browser starts in 640x480.

```bash
source ~/emsdk/emsdk_env.sh
web/package.sh OUT/ QUAKE.cue          # the engine, the game, the disc
```

`OUT/` is then the package: `rquake.mjs` + `rquake.wasm`, `id1/*.pak`
(unpacked from your CD by `rquake-cd`), `disc/` (your image) and
`manifest.json` (every file's size and SHA-256, and the CD's track
table). `web/index.html` is a bare page that plays it; the portfolio site
loads it the same way. The game's files are copyrighted: never put them
in a public repository.

### On a PC

The engine also builds and runs on a Linux PC, drawing into PPM files and
recording its sound to a WAV, for testing without a Pi:

```bash
make -C WinQuake -f Makefile.rquake VIDEO=ppm
WinQuake/build-ppm/rquake-cd install CD/YOUR.cue /tmp/quake
RQUAKE_FAKE_PANEL=1920x1200 RQUAKE_FAKE_FRAME=999999 RQUAKE_CD=CD/YOUR.cue \
  WinQuake/build-ppm/rquake -basedir /tmp/quake -timedemoquit +vid_mode 6 +timedemo demo1
```

## Repository layout

```
WinQuake/                 id Software's WinQuake source (GPL-2.0), ported
  Makefile.rquake         the build (DRM, or VIDEO=ppm on a PC)
  sys_rquake.c            main loop, files (atomic writes to the card)
  vid_rquake.c            video modes, colours, the Video Options menu, input
  r_jobs.c                drawing on all cores
  slow_rquake.c           slow-frames.txt
  snd_rquake.c            Quake's sound mix -> the platform audio thread
  cd_rquake.c             CD music from the disc image's audio tracks
QW/, qw-qc/               QuakeWorld (not used yet)
src/platform/             hardware layer, shared with Raspberry DOOM
src/cd/                   CUE/BIN, ISO 9660, LHA; rquake-cd
buildroot/                Buildroot external tree (BR2_EXTERNAL)
CD/                       your disc image, for development cards (ignored)
scripts/build.sh          one-command image build
docs/DEVELOPMENT.md       development notes
```

## Licence

The engine is id Software's GPL release of Quake (see `gnu.txt`); the
platform layer and the rest of this repository are GPL-2.0 as well. Quake
and its data are id Software's: bring your own CD.
