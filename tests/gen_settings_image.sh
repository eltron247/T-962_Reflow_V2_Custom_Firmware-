#!/bin/sh
# Rewrites tests/settings_9295408.h: builds gen_settings_image.c against commit 9295408's own sources, so that
# the images are what that firmware really wrote. Needed again only if the images' values should change.
set -eu
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT
git -C "$repo" archive 9295408 | tar -x -C "$work"
cd "$work"
sources=$(ls Src/*.c | grep -v 'main.c\|stm32f1xx_it.c\|hal_msp\|syscalls\|sysmem\|system_stm')
# shellcheck disable=SC2086 # One argument per source.
gcc -std=gnu11 -O1 -w -Itests/host -IInc "$repo/tests/gen_settings_image.c" $sources tests/host/hal_stub.c -lm -o gen
./gen > "$repo/tests/settings_9295408.h"
