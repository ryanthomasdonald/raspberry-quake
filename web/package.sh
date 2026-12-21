#!/usr/bin/env bash
# Build Raspberry Quake's web package: what the portfolio site (and the
# test page, web/index.html) loads.
#
#   web/package.sh OUTDIR                 the engine only (rquake.mjs,
#                                         rquake.wasm) and the manifest
#   web/package.sh OUTDIR QUAKE.cue       ... and the game, from your own
#                                         Quake CD image: id1/pak*.pak
#                                         (unpacked by rquake-cd) and the
#                                         image itself in disc/ (its CD
#                                         audio is streamed from it)
#   web/package.sh --link OUTDIR QUAKE.cue  the same, the image linked
#                                         instead of copied (saves 650 MB)
#
# OUTDIR is e.g. the site's site/public/games/quake. The engine is built
# with Emscripten (emcc on the PATH: source emsdk_env.sh) unless
# WinQuake/build-web already has it; with only the game to add (no emcc),
# an existing rquake.mjs/rquake.wasm in OUTDIR is kept.
#
# The game's files are copyrighted (id Software): never commit them to a
# public repository. manifest.json lists every file with its size and
# SHA-256, and the disc's audio tracks (file, byte offset, frames).
set -euo pipefail

LINK=0
if [ "${1:-}" = "--link" ]; then
	LINK=1
	shift
fi
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
	sed -n '2,24p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
fi
OUT=$1
CUE=${2:-}
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

# --- the engine
WEB="$ROOT/WinQuake/build-web"
if command -v emcc >/dev/null 2>&1; then
	make -C "$ROOT/WinQuake" -f Makefile.rquake VIDEO=web -j4 >/dev/null
fi
if [ -f "$WEB/rquake.mjs" ] && [ -f "$WEB/rquake.wasm" ]; then
	cp "$WEB/rquake.mjs" "$WEB/rquake.wasm" "$OUT/"
elif [ ! -f "$OUT/rquake.mjs" ] || [ ! -f "$OUT/rquake.wasm" ]; then
	echo "package.sh: no engine: install Emscripten (emsdk) and source emsdk_env.sh" >&2
	exit 1
fi

# --- the game, from the CD image
if [ -n "$CUE" ]; then
	[ -r "$CUE" ] || { echo "package.sh: can't read $CUE" >&2; exit 1; }
	TMP="$(mktemp -d)"
	trap 'rm -rf "$TMP"' EXIT
	# rquake-cd, built for this machine (a C compiler is all it needs)
	cc -O2 -std=gnu11 -w -I"$ROOT/src/cd" "$ROOT"/src/cd/{rquake-cd,disc,lha}.c -o "$TMP/rquake-cd"
	echo "package.sh: unpacking the game from $CUE"
	"$TMP/rquake-cd" install "$CUE" "$TMP/game" >/dev/null
	mkdir -p "$OUT/id1"
	cp "$TMP"/game/id1/*.pak "$OUT/id1/"
	"$TMP/rquake-cd" tracks "$CUE" > "$TMP/tracks.json"
	# the image: the CUE and every file its audio tracks are in
	mkdir -p "$OUT/disc"
	CUEDIR="$(cd "$(dirname "$CUE")" && pwd)"
	cp "$CUE" "$OUT/disc/"
	python3 -c 'import json,sys; print("\n".join(sorted({t["file"] for t in json.load(open(sys.argv[1])).values()})))' \
		"$TMP/tracks.json" | while IFS= read -r f; do
		rm -f "$OUT/disc/$f"
		if [ $LINK = 1 ]; then
			ln -s "$CUEDIR/$f" "$OUT/disc/$f"
		else
			echo "package.sh: copying the disc image ($f)"
			cp "$CUEDIR/$f" "$OUT/disc/"
		fi
	done
	cp "$TMP/tracks.json" "$OUT/.tracks.json"
fi

# --- the manifest (and the README)
VERSION="$(git -C "$ROOT" describe --tags --always --dirty 2>/dev/null || echo unknown)"
python3 - "$OUT" "$VERSION" <<'PY'
import hashlib, json, os, sys
out, version = sys.argv[1], sys.argv[2]
def info(rel):
    p = os.path.join(out, rel)
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return {"size": os.path.getsize(p), "sha256": h.hexdigest()}
files = {}
for rel in ("rquake.mjs", "rquake.wasm"):
    files[rel] = info(rel)
game = []
if os.path.isdir(os.path.join(out, "id1")):
    for name in sorted(os.listdir(os.path.join(out, "id1"))):
        if name.lower().endswith(".pak"):
            rel = "id1/" + name
            files[rel] = info(rel)
            game.append(rel)
disc = None
tp = os.path.join(out, ".tracks.json")
if os.path.exists(tp):
    tracks = json.load(open(tp))
    for t in tracks.values():
        rel = "disc/" + t["file"]
        if rel not in files:
            files[rel] = info(rel)
    disc = {"base": "disc/", "tracks": tracks}
manifest = {
    "name": "raspberry-quake (web)",
    "version": version,
    "source": "https://github.com/ryanthomasdonald/raspberry-quake",
    "module": "rquake.mjs",
    # Quake's resolution (vid_mode 5, 640x480: Options > Video Options
    # changes it), always shown at 4:3
    "native": {"width": 640, "height": 480, "aspect": "4:3"},
    # where the page puts the game's files, and Quake's arguments
    "basedir": "/quake",
    "args": ["-basedir", "/quake", "-mode", "5"],
    "game": game,
    "files": files,
}
if disc:
    manifest["disc"] = disc
with open(os.path.join(out, "manifest.json"), "w") as f:
    json.dump(manifest, f, indent=2)
    f.write("\n")
print("package.sh: %s: %s, %d game file(s)%s" % (out, version, len(game),
      ", CD audio: %d tracks" % len(disc["tracks"]) if disc else ", no CD audio"))
PY
rm -f "$OUT/.tracks.json"
cat > "$OUT/README.txt" <<'EOF'
Quake for this site: the raspberry-quake engine (id Software's WinQuake,
software renderer, GPL) built for the browser with Emscripten. Source code:
https://github.com/ryanthomasdonald/raspberry-quake ("web/package.sh").

  rquake.mjs, rquake.wasm  the engine (GPL-2.0)
  id1/*.pak                the game, unpacked from your own Quake CD image
                           (copyrighted by id Software: not for a public
                           repository)
  disc/                    the CD image itself: its music is streamed from
                           it (HTTP Range requests), as the Pi plays it
  manifest.json            the package: version, files, sizes, checksums,
                           the CD's audio tracks

Built by the raspberry-quake repository; copied here as it is.
EOF
