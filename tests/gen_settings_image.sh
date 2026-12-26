#!/bin/sh
# Rewrites tests/settings_9295408.h, tests/settings_stage6.h and tests/settings_2b67a7b.h: builds gen_settings_image.c
# against each commit's own sources, so that each image is what that firmware really wrote.
# For another stage6 head, change STAGE6 and run this again.
set -eu
STAGE6=3595ae2
repo=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT

# image NAME COMMIT FILE
image() {
    mkdir "$work/$1"
    git -C "$repo" archive "$2" | tar -x -C "$work/$1"
    commit=$(git -C "$repo" rev-parse "$2^{commit}")
    (
        cd "$work/$1"
        sources=$(ls Src/*.c | grep -v 'main.c\|stm32f1xx_it.c\|hal_msp\|syscalls\|sysmem\|system_stm')
        model=
        if grep -q settings_set_heat_model Inc/settings.h; then model=-DHAS_MODEL; fi
        if grep -q finish_beep Inc/settings.h; then model="$model -DHAS_BEEP"; fi
        if grep -q unified_offset Inc/settings.h; then model="$model -DHAS_UNIFIED"; fi
        # The host stubs wrap these two functions; a commit without them ignores the option.
        # shellcheck disable=SC2086 # One argument per source.
        gcc -std=gnu11 -O1 -w $model -Itests/host -IInc "$repo/tests/gen_settings_image.c" $sources \
            tests/host/hal_stub.c -Wl,--wrap=heat_model_lost -Wl,--wrap=control_preheated -lm -o gen
        ./gen "$1" "$commit" > image.h
    )
    mv "$work/$1/image.h" "$repo/tests/$3"
}

image 9295408 9295408 settings_9295408.h
image STAGE6 "$STAGE6" settings_stage6.h
image 2B67A7B 2b67a7b settings_2b67a7b.h
