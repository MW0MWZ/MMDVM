#!/bin/bash
#
# Builds the firmware for every Teensy board in boards.json ("teensy")
# with Teensyduino, and writes teensy.json and SHA256SUMS beside the
# images.
#
#   scripts/teensy_build.sh <output dir>
#
# Each board is built from the committed tree (HEAD), copied out, with only
# its define / undefine applied to Config.h, and GitVersion.h written as
# the Makefile writes it (MADEBYMAKEFILE), so the firmware reports
# "GitID #<commit>" as the STM32 builds do. Each gives <id>.hex (what the
# Teensy Loader takes) and <id>.bin (the same image, from address 0).
#
# These are not in firmware.json (see boards.json's _teensy).
#
# Fails when a Teensy board's id is used twice (or by an STM32 board), or
# two boards with the same pcb have the same MCU.
#
# Needs: arduino-cli with PJRC's teensy:avr core installed (the version
# the CI installs), git, jq, sha256sum, strings.

set -euo pipefail

OUT=$(realpath -m "${1:?usage: $0 <output dir>}")
SRC=$(cd "$(dirname "$0")/.." && pwd)
COMMIT=$(git -C "$SRC" rev-parse HEAD)
SHORT=$(git -C "$SRC" rev-parse --short HEAD)
MAP=$(git -C "$SRC" show "$COMMIT:boards.json")
DATE=$(git -C "$SRC" show "$COMMIT:Version.h" | sed -nE 's/^#define[[:space:]]+VERSION[[:space:]]+"([0-9]{8})".*/\1/p')
if [ -z "$DATE" ]; then
	echo "Version.h: no VERSION" >&2
	exit 1
fi

# The map: unique ids (with the STM32 boards'), and each pcb's MCUs apart
dupes=$(jq -r '[(.boards[], .teensy[]) | .id, (.aliases // [])[]] | group_by(.) | map(select(length > 1) | .[0]) | .[]' <<<"$MAP")
if [ -n "$dupes" ]; then
	echo "boards.json: names used twice: $dupes" >&2
	exit 1
fi
samechip=$(jq -r '[.teensy[] | select(.pcb)] | group_by(.pcb + " " + .mcu) | map(select(length > 1) | map(.id) | join(", ")) | .[]' <<<"$MAP")
if [ -n "$samechip" ]; then
	echo "boards.json: Teensy boards with the same pcb and MCU: $samechip" >&2
	exit 1
fi
if ! jq -e '.teensy | all(.id and .name and (.fqbn | startswith("teensy:avr:")) and .mcu)' <<<"$MAP" >/dev/null; then
	echo "boards.json: each Teensy board needs an id, a name, a teensy:avr fqbn and its mcu" >&2
	exit 1
fi

core=$(arduino-cli core list --format json | jq -r '(.platforms // .)[] | select(.id == "teensy:avr") | .installed_version // .installed')
if [ -z "$core" ] || [ "$core" = null ]; then
	echo "arduino-cli: the teensy:avr core is not installed" >&2
	exit 1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
rm -f "$OUT"/*.hex "$OUT"/*.bin "$OUT/teensy.json" "$OUT/SHA256SUMS"

boards='[]'
while read -r entry; do
	id=$(jq -r .id <<<"$entry")
	fqbn=$(jq -r .fqbn <<<"$entry")
	echo "=== $id ($fqbn)"
	# Arduino builds a sketch from a directory of its name
	tree="$WORK/src/MMDVM"
	rm -rf "$WORK/src" "$WORK/build"
	mkdir -p "$tree"
	git -C "$SRC" archive "$COMMIT" | tar -x -C "$tree"
	rm -rf "$tree/STM32F4XX_Lib" "$tree/STM32F7XX_Lib"
	for name in $(jq -r '(.undefine // [])[]' <<<"$entry"); do
		sed -i -E "s|^([[:space:]]*#define[[:space:]]+$name\b)|// \1|" "$tree/Config.h"
	done
	for name in $(jq -r '(.define // [])[]' <<<"$entry"); do
		sed -i -E "0,/^#endif/s|^#endif|#define $name\n\n#endif|" "$tree/Config.h"
	done
	echo "#define GITVERSION \"$SHORT\"" > "$tree/GitVersion.h"
	# MADEBYMAKEFILE (for GitVersion.h) with the core's own dependency
	# flags: the one build property its recipes leave for this
	arduino-cli compile --fqbn "$fqbn" --build-path "$WORK/build" --output-dir "$WORK/out" \
		--build-property "build.flags.dep=-MMD -DMADEBYMAKEFILE" "$tree" | grep -E 'Sketch uses|Global variables'
	cp "$WORK/out/MMDVM.ino.hex" "$OUT/$id.hex"
	objcopy=$(find "$HOME/.arduino15/packages/teensy/tools" -path '*/bin/arm-none-eabi-objcopy' | head -1)
	"$objcopy" -O binary "$WORK/out/MMDVM.ino.elf" "$OUT/$id.bin"

	# What the board will answer to GET_VERSION, read from the image itself
	description=$(grep -m1 -E '^MMDVM .* GitID #' < <(strings -n 8 "$OUT/$id.bin") || true)
	if [[ $description != *"GitID #$SHORT"* ]]; then
		echo "$id: no version string for $SHORT in its image (${description:-none})" >&2
		exit 1
	fi
	boards=$(jq --argjson entry "$entry" --arg description "$description" \
		--arg hex "$id.hex" --arg hexsha "$(sha256sum "$OUT/$id.hex" | cut -d' ' -f1)" \
		--arg bin "$id.bin" --arg binsha "$(sha256sum "$OUT/$id.bin" | cut -d' ' -f1)" \
		--argjson size "$(stat -c %s "$OUT/$id.bin")" \
		'. + [{id: $entry.id, name: $entry.name, fqbn: $entry.fqbn, mcu: $entry.mcu,
		       file: $hex, sha256: $hexsha, bin: $bin, bin_sha256: $binsha, size: $size,
		       description: $description,
		       tcxo: ($description | capture(" [0-9]{8} (?<t>.*) GitID #").t)}
		      + (if $entry.pcb then {pcb: $entry.pcb} else {} end)]' <<<"$boards")
done < <(jq -c '.teensy[]' <<<"$MAP")

jq -n --arg version "v$DATE" --arg commit "$COMMIT" --arg gitid "$SHORT" --arg core "$core" \
	--arg built "$(date -u +%Y-%m-%dT%H:%M:%SZ)" --argjson boards "$boards" \
	'{format: 1, family: "MMDVM-Teensy", version: $version, commit: $commit, gitid: $gitid, teensyduino: $core, built: $built, boards: $boards}' \
	> "$OUT/teensy.json"

(cd "$OUT" && sha256sum -- *.hex *.bin teensy.json > SHA256SUMS)

echo
jq -r '"\(.version), GitID \(.gitid), teensy:avr \(.teensyduino)"' "$OUT/teensy.json"
jq -r '.boards[] | "\(.file)\t\(.mcu)\t\(.size) bytes\t\(.description)"' "$OUT/teensy.json"
