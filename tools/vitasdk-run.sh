#!/bin/sh
# Run a command inside the pinned official VitaSDK image, with the checkout
# mounted at /workspace:
#
#   tools/vitasdk-run.sh sh -c 'arm-vita-eabi-gcc --version'
set -eu

image=${PTE_VITASDK_IMAGE:-vitasdk/vitasdk@sha256:8f3dff1177e42cfda69f4737fb54c97fcb2e251781784e67bca21424ee49fd40}
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd -P)

exec docker run --rm \
    --user "$(id -u):0" \
    --env HOME=/tmp \
    --volume "$root:/workspace" \
    --workdir /workspace \
    "$image" \
    "$@"
