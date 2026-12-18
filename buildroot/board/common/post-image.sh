#!/bin/bash
# Raspberry Quake post-image: assembles the boot partition and sdcard.img.
#
# Boot (FAT32, 2 GiB, "RQUAKEBOOT"): firmware config, kernel, device
#   trees, overlays, rquake.env, a CD/ folder for the user's Quake disc
#   image (BIN/CUE) and Quake/ for the game data unpacked from it on the
#   first start, settings and saves. Sized for a full CD image (~650 MB)
#   with plenty to spare for its unpacked data and later mission packs.
# Root (ext4): the Buildroot root filesystem.
set -euo pipefail

BOARD_DIR="$(dirname "$0")"
GENIMAGE_CFG="${BINARIES_DIR}/genimage.cfg"
GENIMAGE_TMP="${BUILD_DIR}/genimage.tmp"

# The disc image goes on the FAT partition so it can be managed from any
# PC: every .cue/.bin/.img in the repository's CD/ folder (never committed:
# the Quake data is copyrighted; see CD/README.md) is copied there, so a
# development card starts with the game. Users copy their own.
CD_SRC="$(cd "${BOARD_DIR}/../../../CD" && pwd)"
rm -rf "${BINARIES_DIR}/CD"
mkdir -p "${BINARIES_DIR}/CD"
find "${CD_SRC}" -maxdepth 1 -type f \( -iname '*.cue' -o -iname '*.bin' \
	-o -iname '*.img' -o -name 'README.md' \) -exec cp {} "${BINARIES_DIR}/CD/" \;
cp "${BOARD_DIR}/bootfs/rquake.env" "${BINARIES_DIR}/rquake.env"
# Per-board defaults: board/<board>/rquake.env (the board being the folder
# of the defconfig's config.txt), if there is one, replaces the matching
# KEY=value lines (the Pi 5, which has no jack, picks its sound card
# automatically).
FW_CONFIG="$(sed -n 's/^BR2_PACKAGE_RPI_FIRMWARE_CONFIG_FILE="\(.*\)"$/\1/p' "${BR2_CONFIG}")"
BOARD_ENV="${BOARD_DIR}/../$(basename "$(dirname "${FW_CONFIG}")")/rquake.env"
if [ -n "${FW_CONFIG}" ] && [ -f "${BOARD_ENV}" ]; then
	# (not a pipe into the loop: its exit must stop the build)
	while IFS= read -r line; do
		key="${line%%=*}"
		if ! grep -q "^${key}=" "${BINARIES_DIR}/rquake.env"; then
			echo "post-image: ${key} (from ${BOARD_ENV}) is not in rquake.env" >&2
			exit 1
		fi
		# (| as the delimiter; escape the replacement's \ & |)
		val="$(printf '%s' "${line}" | sed 's/[\\&|]/\\&/g')"
		sed -i "s|^${key}=.*|${val}|" "${BINARIES_DIR}/rquake.env"
	done < <(grep -E '^[A-Z_][A-Z0-9_]*=' "${BOARD_ENV}")
fi

FILES=()
for f in "${BINARIES_DIR}"/*.dtb "${BINARIES_DIR}"/rpi-firmware/*; do
	FILES+=( "${f#${BINARIES_DIR}/}" )
done
FILES+=( Image rquake.env CD )

{
	echo 'image boot.vfat {'
	echo '	vfat {'
	echo '		label = "RQUAKEBOOT"'
	echo '		files = {'
	for f in "${FILES[@]}"; do
		echo "			\"${f}\","
	done
	echo '		}'
	echo '	}'
	echo '	size = 512M'
	echo '}'
	echo
	echo 'image sdcard.img {'
	echo '	hdimage {'
	echo '	}'
	echo '	partition boot {'
	echo '		partition-type = 0xC'
	echo '		bootable = "true"'
	echo '		image = "boot.vfat"'
	echo '	}'
	echo '	partition rootfs {'
	echo '		partition-type = 0x83'
	echo '		image = "rootfs.ext4"'
	echo '	}'
	echo '}'
} > "${GENIMAGE_CFG}"

trap 'rm -rf "${ROOTPATH_TMP}"' EXIT
ROOTPATH_TMP="$(mktemp -d)"
rm -rf "${GENIMAGE_TMP}"

genimage \
	--rootpath "${ROOTPATH_TMP}" \
	--tmppath "${GENIMAGE_TMP}" \
	--inputpath "${BINARIES_DIR}" \
	--outputpath "${BINARIES_DIR}" \
	--config "${GENIMAGE_CFG}"
