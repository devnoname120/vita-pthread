#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)

# fetch_checkout <repository> <revision> <destination> [sparse directory...]
fetch_checkout() {
    repository=$1
    revision=$2
    destination=$3
    shift 3

    if [ ! -d "$destination/.git" ]; then
        mkdir -p "$destination"
        git -C "$destination" init -q
        git -C "$destination" remote add origin "$repository"
        if [ "$#" -gt 0 ]; then
            git -C "$destination" sparse-checkout set "$@"
            git -C "$destination" fetch -q --depth 1 --filter=blob:none \
                origin "$revision"
        else
            git -C "$destination" fetch -q --depth 1 origin "$revision"
        fi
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

# musl's own server rejects anonymous clones at times; this is its mirror.
fetch_checkout \
    git://repo.or.cz/libc-test.git \
    63e36e934e8f2bedf645303a90b64098e2af6c8f \
    "$root/build/external/libc-test-63e36e93"

fetch_checkout \
    https://git.code.sf.net/p/pthreads4w/code \
    8e467a62a14fd9de15af33beec0a913d23f4d2f9 \
    "$root/build/external/pthreads4w-8e467a62"

fetch_checkout \
    https://github.com/mingw-w64/mingw-w64.git \
    6944a25db1fa10a7a145ec75f1f3fb48476e20f1 \
    "$root/build/external/mingw-w64-6944a25d" \
    mingw-w64-libraries/winpthreads/tests

fetch_checkout \
    https://github.com/zephyrproject-rtos/zephyr.git \
    f285ae545bc1e2abcad517376df7b996c4b074ad \
    "$root/build/external/zephyr-f285ae54" \
    tests/subsys/portability/posix

# Android 16.0.0 r4.
fetch_checkout \
    https://android.googlesource.com/platform/bionic \
    f22516cbc67e81c13cf943ce02f01b8929a98726 \
    "$root/build/external/bionic-f22516cb" \
    tests

# GCC 15.2.0, the release VitaSDK ships.
fetch_checkout \
    https://github.com/gcc-mirror/gcc.git \
    5115c7e447fc07457443df874bf57840e8316d5f \
    "$root/build/external/gcc-15.2.0" \
    libstdc++-v3/testsuite/30_threads libstdc++-v3/testsuite/util
