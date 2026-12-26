#!/bin/sh
set -eu

image=${PTE_VITASDK_IMAGE:-vitasdk/vitasdk@sha256:8f3dff1177e42cfda69f4737fb54c97fcb2e251781784e67bca21424ee49fd40}
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)

docker run --rm \
    --user "$(id -u):0" \
    --env HOME=/tmp \
    --volume "$root:/workspace" \
    --workdir /workspace \
    "$image" \
    sh -eu -c '
        cmake --fresh -S . -B build/official-vitasdk -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
            -DPTE_BUILD_TESTS=OFF \
            -DPTE_BUILD_VITA_TESTS=ON
        cmake --build build/official-vitasdk --parallel
        sh tools/vita/check-links.sh build/official-vitasdk/libpthread.a
        cmake --install build/official-vitasdk \
            --prefix build/official-vitasdk/package
        sh tools/vita/check-package.sh . build/official-vitasdk/package
    '
