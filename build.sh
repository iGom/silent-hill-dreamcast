#!/usr/bin/env bash
# Builds the Dreamcast disc image from your own Silent Hill (USA) disc.
#
#   ./build.sh "/path/to/Silent Hill (USA).bin"
#   -> dc_port/build/cdi/silenthill.cdi
#
# Environment: KOS_BASE (KallistiOS folder, if environ.sh is not loaded),
# MKDCDISC (path to mkdcdisc), SH_DC_DATA (output folder), FPS=1, DEBUG=1.
set -eu

ROOT="$(cd "$(dirname "$0")" && pwd)"
BIN="${1:-}"
if [ -z "$BIN" ] || [ ! -f "$BIN" ]; then
    echo "usage: $0 \"/path/to/Silent Hill (USA).bin\"" >&2
    exit 1
fi

python3 - "$BIN" <<'PY'
import os, sys
path = sys.argv[1]
size = os.path.getsize(path)
if size % 2352:
    sys.exit("error: %s is not a raw 2352-byte-sector image (.bin of a .bin/.cue dump)" % path)
with open(path, "rb") as f:
    head = f.read(2352 * 40)
if b"SLUS_007.07" not in head:
    sys.exit("error: this is not Silent Hill USA (SLUS-00707)")
PY

OUT="${SH_DC_DATA:-$ROOT/dc_port/build/cdi}"
mkdir -p "$OUT"
export SH_DC_DATA="$OUT"

if [ ! -f "$ROOT/pc_port/PsyCross/src/gte/PsyX_GTE.cpp" ]; then
    echo "=== PsyCross submodule ==="
    git -C "$ROOT" submodule update --init pc_port/PsyCross
fi

pack() {
    local name="$1" tool="$2"; shift 2
    if [ -f "$OUT/$name" ]; then
        echo "=== $name already built, skipping (delete it to rebuild) ==="
        return
    fi
    echo "=== $name ==="
    python3 "$ROOT/dc_port/tools/$tool" "$BIN" "$OUT/$name.tmp" "$@"
    mv "$OUT/$name.tmp" "$OUT/$name"
}
pack DISC.PAK mkdiscpack.py --dirs ALL
pack XA.PAK   mkxapack.py
pack FMV.PAK  mkfmvpack.py

bash "$ROOT/dc_port/build_dc.sh"

echo
echo "=== CDI ==="
bash "$ROOT/dc_port/tools/make_cdi.sh" silenthill
