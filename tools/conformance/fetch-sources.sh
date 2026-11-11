#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)

fetch_checkout() {
    repository=$1
    revision=$2
    destination=$3

    if [ ! -d "$destination/.git" ]; then
        mkdir -p "$destination"
        git -C "$destination" init -q
        git -C "$destination" remote add origin "$repository"
        git -C "$destination" fetch -q --depth 1 origin "$revision"
        git -C "$destination" checkout -q --detach FETCH_HEAD
    fi

    actual=$(git -C "$destination" rev-parse HEAD)
    [ "$actual" = "$revision" ] || {
        echo "$destination is at $actual, expected $revision" >&2
        exit 1
    }
    git -C "$destination" diff --quiet
    git -C "$destination" diff --cached --quiet
}

fetch_checkout \
    https://github.com/linux-test-project/ltp.git \
    2279d708c817db657611a30c427c7d06c4360049 \
    "$root/build/external/ltp-20260930"

fetch_checkout \
    https://github.com/bytecodealliance/open-posix-test-suite.git \
    d59ca0323d2ed0884cb104676986923abaaa84ca \
    "$root/build/external/open-posix-bytecode-d59ca032"
