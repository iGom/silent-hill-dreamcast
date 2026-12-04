#!/usr/bin/env bash
# Build do port de Dreamcast -> dc_port/bin/silenthill.elf
#
#   ./dc_port/build_dc.sh
#   SH_OPT='-O2' ./dc_port/build_dc.sh
#
# A compilação é delegada ao dc_gate.sh: o gate é dono da lista de fontes e das
# flags, então o ELF é por construção exatamente o que o gate verificou.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
if [ -z "${KOS_BASE:-}" ]; then
    for d in /opt/toolchains/dc/kos "$HOME/Dreamcast/sdk/kos"; do
        [ -f "$d/environ.sh" ] && { KOS_BASE="$d"; break; }
    done
fi
KOS_BASE="${KOS_BASE:-/opt/toolchains/dc/kos}"
# environ.sh referencia variáveis não definidas.
set +u; . "$KOS_BASE/environ.sh"; set -u
OUT="$SCRIPT_DIR/bin"
GATE="$SCRIPT_DIR/build/gate"
mkdir -p "$OUT"
rm -f "$OUT/silenthill.elf"

echo "=== compile ==="
# DEBUG=1: log copiado para a VMU (SH_DC_DEBUG). Release não toca a VMU para log.
OPT="${SH_OPT:--O2}"
[ "${DEBUG:-0}" = "1" ] && OPT="$OPT -DSH_DC_DEBUG=1"
# AUTOPAD=<s> (só com DEBUG=1): aperta Cross a cada 2 s a partir de s segundos.
[ -n "${AUTOPAD:-}" ] && OPT="$OPT -DSH_DC_AUTOPAD=$AUTOPAD"
# PROF=<s> (só com DEBUG=1): profiler por amostragem de PC a partir de s segundos.
[ -n "${PROF:-}" ] && OPT="$OPT -DSH_DC_PROF=$PROF"
# FPS=1: contador de FPS no canto da tela (gpu_pvr.c Pvr_FpsOverlay).
[ "${FPS:-0}" = "1" ] && OPT="$OPT -DSH_DC_SHOW_FPS=1"
SH_OPT="$OPT" bash "$SCRIPT_DIR/dc_gate.sh"

echo
echo "=== link ($(ls "$GATE"/*.o | wc -l) objects) ==="
# kos-c++: PsyX_GTE.cpp é C++, e o g++ cuida dos ctors globais.
if ! kos-c++ -o "$OUT/silenthill.elf" "$GATE"/*.o \
        -Wl,-Map="$SCRIPT_DIR/build/silenthill.map",--cref -lm \
        2> "$SCRIPT_DIR/build/link.log"; then
    echo "LINK FAILED"
    echo
    echo "undefined symbols by count (this IS the HAL surface still to write):"
    grep -oE "undefined reference to \`[^']+'" "$SCRIPT_DIR/build/link.log" \
        | sed "s/undefined reference to \`//; s/'$//" | sort | uniq -c | sort -rn | head -80
    echo
    echo "distinct undefined symbols: $(grep -oE "undefined reference to \`[^']+'" \
        "$SCRIPT_DIR/build/link.log" | sort -u | wc -l)"
    echo
    echo "other link errors:"
    grep -v "undefined reference to" "$SCRIPT_DIR/build/link.log" \
        | grep -vE "^$|In function|first defined here|more undefined references" | head -20
    exit 1
fi

echo
echo "=== size ==="
sh-elf-size "$OUT/silenthill.elf"
sh-elf-size -A "$OUT/silenthill.elf" | awk '$1 ~ /^\.(text|rodata|data|bss|ctors|dtors|eh_frame|gcc_except_table|tdata|tbss)/ {printf "  %-20s %9d bytes  (%6.2f MB)\n", $1, $2, $2/1048576}'
END=$(sh-elf-nm "$OUT/silenthill.elf" | awk '$3=="_end"{print $1}')
python3 - "$END" <<'PY'
import sys
end = int(sys.argv[1], 16)
ram_top = 0x8D000000
kstack = 64 * 1024            # pilha do kernel do KOS (THD_KERNEL_STACK_SIZE)
load = 0x8C010000
img = end - load
heap = ram_top - kstack - end
print(f"  imagem carregada  : {img/1048576:6.2f} MB  (0x8C010000..0x{end:08X})")
print(f"  heap disponível   : {heap/1048576:6.2f} MB  (de 16 MB; menos 64 KB pilha do kernel)")
PY
