#!/usr/bin/env bash
# Build the Raspberry Quake SD card image.
#
#   scripts/build.sh                 configure (first run) and build
#   RQUAKE_BOARD=<board> scripts/build.sh
#                                    another board's defconfig (only pi4,
#                                    the default, so far)
#   RQUAKE_RELEASE=1 scripts/build.sh the release image: the board's
#                                    defconfig plus configs/release.fragment
#                                    (no login, SSH, network or debug
#                                    tools), into output-<board>-release/
#   scripts/build.sh menuconfig      any Buildroot make target
#   scripts/build.sh rquake-quake-rebuild all
#                                    rebuild after changing WinQuake/ or src/
#                                    (Buildroot copies local sources once)
#
# Buildroot itself is downloaded (pinned version, hash-checked) into
# .buildroot/ and builds into output-<board>/ (e.g. output-pi4/).
# The result is <output>/images/sdcard.img. Downloads are shared.
set -euo pipefail

BR_VERSION=2026.08.2
BR_SHA256=bc9497c8e3a734c277e541e2f7fcf9a6275dc92f75bd2f753b05981c54be8705
BOARD="${RQUAKE_BOARD:-pi4}"
DEFCONFIG="raspberry_quake_${BOARD}_defconfig"

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BR_DIR="${ROOT}/.buildroot/buildroot-${BR_VERSION}"
RELEASE="${RQUAKE_RELEASE:-0}"
if [ "${RELEASE}" = 1 ]; then
	OUT="${RQUAKE_OUTPUT:-${ROOT}/output-${BOARD}-release}"
else
	OUT="${RQUAKE_OUTPUT:-${ROOT}/output-${BOARD}}"
fi
if [ ! -f "${ROOT}/buildroot/configs/${DEFCONFIG}" ]; then
	echo "Unknown board '${BOARD}': no buildroot/configs/${DEFCONFIG}" >&2
	exit 1
fi
DL="${BR2_DL_DIR:-${ROOT}/.buildroot/dl}"

if [ ! -d "${BR_DIR}" ]; then
	mkdir -p "${ROOT}/.buildroot"
	tarball="${ROOT}/.buildroot/buildroot-${BR_VERSION}.tar.xz"
	echo ">>> Downloading Buildroot ${BR_VERSION}"
	curl -fL -o "${tarball}" \
		"https://buildroot.org/downloads/buildroot-${BR_VERSION}.tar.xz"
	echo "${BR_SHA256}  ${tarball}" | sha256sum -c -
	tar -C "${ROOT}/.buildroot" -xf "${tarball}"
	rm -f "${tarball}"
fi

export BR2_DL_DIR="${DL}"
make_br() {
	make -C "${BR_DIR}" O="${OUT}" BR2_EXTERNAL="${ROOT}/buildroot" "$@"
}

# (Re)apply the defconfig on the first run and whenever the committed one
# changes. Note: this discards local 'menuconfig' edits; save those with
# 'scripts/build.sh savedefconfig' first.
DEFCONFIG_FILE="${ROOT}/buildroot/configs/${DEFCONFIG}"
if [ "${RELEASE}" = 1 ]; then
	# the board's defconfig with the release fragment's lines after it
	# (later lines win); rewritten only when it changes
	mkdir -p "${OUT}"
	combined="${OUT}/rquake_release_defconfig"
	cat "${DEFCONFIG_FILE}" "${ROOT}/buildroot/configs/release.fragment" > "${combined}.new"
	if cmp -s "${combined}.new" "${combined}"; then
		rm -f "${combined}.new"
	else
		mv -f "${combined}.new" "${combined}"
	fi
	if [ ! -f "${OUT}/.config" ] || [ "${combined}" -nt "${OUT}/.config" ]; then
		make_br defconfig BR2_DEFCONFIG="${combined}"
	fi
elif [ ! -f "${OUT}/.config" ] || [ "${DEFCONFIG_FILE}" -nt "${OUT}/.config" ]; then
	make_br "${DEFCONFIG}"
fi

if [ $# -gt 0 ]; then
	make_br "$@"
else
	make_br
	echo
	echo ">>> Done: ${OUT}/images/sdcard.img"
fi
