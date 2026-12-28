#!/bin/sh
# A DSS hard disk that starts Patefon with a playlist of the given modules.
#
#   make-patefon-disk.sh <dss-system.img> <PATEFON.EXE> <out.img> <module>...
#
# <dss-system.img> is a raw DSS system disk with its FAT16 partition at LBA 63 (the MAME pack's sp_hdd_sys). Module
# names must be 8.3; they go to C:\PATEFON\MUSIC and into ALL.M3U in the given order. Needs mtools.
set -e
if [ $# -lt 4 ]; then
    sed -n '2,7p' "$0" >&2
    exit 2
fi
system=$1
player=$2
out=$3
shift 3

cp "$system" "$out"
disk="$out@@32256"
work=$(mktemp -d "$(dirname "$out")/patefon-disk.XXXXXX")
trap 'rm -rf "$work"' EXIT

mmd -i "$disk" ::PATEFON ::PATEFON/MUSIC
mcopy -i "$disk" "$player" ::PATEFON/PATEFON.EXE
printf '#EXTM3U\r\n' > "$work/ALL.M3U"
for module in "$@"; do
    name=$(basename "$module" | tr '[:lower:]' '[:upper:]')
    mcopy -i "$disk" "$module" "::PATEFON/MUSIC/$name"
    printf '%s\r\n' "$name" >> "$work/ALL.M3U"
done
mcopy -i "$disk" "$work/ALL.M3U" ::PATEFON/MUSIC/ALL.M3U
printf '@echo off\r\nset PATH=%%BOOTDSK%%\\;%%BOOTDSK%%\\BIN\\;%%BOOTDSK%%\\DSS\\;\r\ncd \\patefon\r\npatefon music\\all.m3u\r\n' > "$work/SYSTEM.BAT"
mcopy -o -i "$disk" "$work/SYSTEM.BAT" ::SYSTEM.BAT
echo "$out: $# modules"
