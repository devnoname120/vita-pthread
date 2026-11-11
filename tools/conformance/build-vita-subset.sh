#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
image=${PTE_VITASDK_IMAGE:-vitasdk/vitasdk@sha256:8f3dff1177e42cfda69f4737fb54c97fcb2e251781784e67bca21424ee49fd40}

"$root/tools/conformance/fetch-sources.sh"
"$root/tools/verify-official-vitasdk.sh"

exec docker run --rm \
    --volume "$root:/workspace" \
    --workdir /workspace \
    "$image" \
    python3 tools/conformance/build_vita_subset.py
