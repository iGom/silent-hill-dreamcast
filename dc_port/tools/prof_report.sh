#!/usr/bin/env bash
# Resolve as linhas [PROF] de um log (flycast_log.sh) em funções, somando os
# blocos de 64 bytes da mesma função.
#   ./dc_port/tools/prof_report.sh dc_port/build/run.log
set -eu
# O ELF que gerou o log (copiado por flycast_log.sh), não o último build.
ELF="${ELF:-$(cd "$(dirname "$0")/.." && pwd)/build/last_run.elf}"
export PATH="/opt/toolchains/dc/sh-elf/bin:$PATH"
LOG="$1"
TOTAL=$(grep -oE '\[PROF\] [0-9]+ samples' "$LOG" | awk '{print $2}' | tail -1)
grep -E '^\[PROF\] 8c[0-9a-f]{6} [0-9]+' "$LOG" | awk '{print $2, $3}' > /tmp/prof.$$
cut -d' ' -f1 /tmp/prof.$$ | sed 's/^/0x/' | sh-elf-addr2line -f -e "$ELF" | paste - - | awk '{print $1}' > /tmp/prof_fn.$$
paste -d' ' /tmp/prof_fn.$$ /tmp/prof.$$ | awk -v t="$TOTAL" '{s[$1]+=$3} END {for (f in s) printf "%6.1f%%  %5d  %s\n", 100*s[f]/t, s[f], f}' | sort -rn | head -30
echo "total de amostras: $TOTAL"
rm -f /tmp/prof.$$ /tmp/prof_fn.$$
