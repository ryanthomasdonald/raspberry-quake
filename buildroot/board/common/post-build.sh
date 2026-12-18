#!/bin/sh
# Raspberry Quake post-build: runs after all packages are installed into
# ${TARGET_DIR}, before the root filesystem image is created.
set -eu

# Mount the FAT boot partition at /boot so the CD image, game data and rquake.env are visible.
mkdir -p "${TARGET_DIR}/boot"
# Read-only: Quake and the launcher make it writable only while
# they write a file (src/platform/bootrw.h), so pulling the power leaves a
# clean card that other computers trust. "flush": vfat writes data out
# early instead of holding it in memory. (inittab runs fsck.fat first.)
sed -i '/^\/dev\/mmcblk0p1/d' "${TARGET_DIR}/etc/fstab"
echo '/dev/mmcblk0p1	/boot	vfat	ro,noatime,flush,umask=022	0	0' \
	>> "${TARGET_DIR}/etc/fstab"
# The root filesystem is never remounted read-write (see inittab).
sed -i 's|^/dev/root\([[:space:]]*/[[:space:]]*ext2[[:space:]]*\)rw,|/dev/root\1ro,|' \
	"${TARGET_DIR}/etc/fstab"

# Services that would write to the (read-only) root filesystem and that a
# Quake machine doesn't need: the random seed file (the Pi has a hardware
# RNG) and cron.
rm -f "${TARGET_DIR}/etc/init.d/S01seedrng" "${TARGET_DIR}/etc/init.d/S50crond"

# The debug serial console differs per board (Pi 5: ttyAMA10 on the
# dedicated UART connector; Pi 4: ttyAMA0 on GPIO 14/15). Point the inittab
# getty at the port chosen in the defconfig.
PORT="$(sed -n 's/^BR2_TARGET_GENERIC_GETTY_PORT="\(.*\)"$/\1/p' "${BR2_CONFIG}")"
if [ -n "${PORT}" ]; then
	sed -i "s|^tty[A-Za-z]*[0-9]*::respawn:/sbin/getty -L tty[A-Za-z]*[0-9]* |${PORT}::respawn:/sbin/getty -L ${PORT} |" \
		"${TARGET_DIR}/etc/inittab"
fi

# The build's version (the git tag or commit it was built from, e.g.
# v1.0.0), for telling cards apart; RQUAKE_VERSION overrides it.
VERSION="${RQUAKE_VERSION:-$(git -C "${BR2_EXTERNAL_RASPBERRY_QUAKE_PATH:-$(dirname "$0")/../..}" describe --tags --always --dirty 2>/dev/null || echo unknown)}"
# and its year (the commit's), for the menu's credit line: "v1.0.0 2026"
YEAR="${RQUAKE_YEAR:-$(git -C "${BR2_EXTERNAL_RASPBERRY_QUAKE_PATH:-$(dirname "$0")/../..}" log -1 --format=%cd --date=format:%Y 2>/dev/null || date +%Y)}"
echo "${VERSION} ${YEAR}" > "${TARGET_DIR}/etc/rquake-version"

# Release image (configs/release.fragment: root login disabled): no
# serial console login, and a marker the launcher checks (it then never
# offers the maintenance login on the panel).
if ! grep -q '^BR2_TARGET_ENABLE_ROOT_LOGIN=y' "${BR2_CONFIG}"; then
	sed -i '/::respawn:\/sbin\/getty /d' "${TARGET_DIR}/etc/inittab"
	echo release > "${TARGET_DIR}/etc/rquake-release"
else
	rm -f "${TARGET_DIR}/etc/rquake-release"
fi

# A test tone for checking the sound output without Quake:
#   aplay -D hw:Headphones /usr/share/rquake/test-tone.wav
# 1 s of 440 Hz in the left channel, then 1 s of 660 Hz in the right, at
# -12 dBFS, 44.1 kHz 16-bit stereo (the format Quake's output uses).
mkdir -p "${TARGET_DIR}/usr/share/rquake"
"${HOST_DIR}/bin/python3" - "${TARGET_DIR}/usr/share/rquake/test-tone.wav" <<'PY'
import math, struct, sys, wave
rate, amp = 44100, int(32767 * 10 ** (-12 / 20))
frames = bytearray()
for ch, freq in ((0, 440.0), (1, 660.0)):
    for i in range(rate):
        fade = min(1.0, i / 441, (rate - i) / 441)   # 10 ms fades: no clicks
        v = int(amp * fade * math.sin(2 * math.pi * freq * i / rate))
        frames += struct.pack('<hh', v if ch == 0 else 0, v if ch == 1 else 0)
with wave.open(sys.argv[1], 'wb') as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(rate)
    w.writeframes(bytes(frames))
PY
