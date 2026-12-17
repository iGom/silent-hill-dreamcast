#!/usr/bin/env bash
# Gera um CDI jogável de dc_port/bin/silenthill.elf + DISC.PAK + XA.PAK + FMV.PAK.
#
#   ./dc_port/tools/make_cdi.sh [nome]      (padrão: silenthill)
#   -> $SH_DC_DATA/<nome>.cdi
#
# SH_DC_DATA: pasta com DISC.PAK/XA.PAK/FMV.PAK e onde o CDI é gravado.
# Padrão: %TEMP%\sh-dc no WSL (onde o flycast_log.sh também procura),
# dc_port/build/cdi no Linux.
#
# O serial é sempre o mesmo (SHDC-00001): o Flycast guarda uma VMU por serial
# do disco, então com serial fixo os saves continuam entre um build e outro.
# No console real a VMU é a mesma de qualquer forma.
#
# -N: sem o enchimento da trilha de dados. O mkdcdisc completa o disco até
# ~700 MB para jogar os dados na borda externa do CD (leitura mais rápida);
# sem ele o CDI fica só com o conteúdo. Os vídeos (~300 KB/s) e os diálogos
# leem bem abaixo da velocidade do drive nas duas formas.
set -eu
NAME="${1:-silenthill}"
DC="$(cd "$(dirname "$0")/.." && pwd)"
if [ -z "${MKDCDISC:-}" ]; then
    MKDCDISC="$(command -v mkdcdisc || true)"
    [ -n "$MKDCDISC" ] || MKDCDISC="$HOME/Dreamcast/mkdcdisc-main/builddir/mkdcdisc"
fi
[ -x "$MKDCDISC" ] || { echo "mkdcdisc não encontrado (instale ou exporte MKDCDISC=...)" >&2; exit 1; }
if [ -n "${SH_DC_DATA:-}" ]; then
    RUN="$SH_DC_DATA"
elif command -v cmd.exe >/dev/null 2>&1 && command -v wslpath >/dev/null 2>&1; then
    RUN="$(wslpath -u "$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')")/sh-dc"
else
    RUN="$DC/build/cdi"
fi
CDI_OUT="${SH_DC_CDI_OUT:-$RUN}"
mkdir -p "$RUN" "$CDI_OUT"
[ -f "$DC/bin/silenthill.elf" ] || { echo "falta $DC/bin/silenthill.elf (rode dc_port/build_dc.sh)" >&2; exit 1; }
ARGS=""
for f in DISC.PAK XA.PAK FMV.PAK; do
    if [ -f "$RUN/$f" ]; then ARGS="$ARGS -f $RUN/$f"; else echo "aviso: sem $RUN/$f" >&2; fi
done
rm -f "$CDI_OUT/$NAME.cdi"
"$MKDCDISC" -q -N -e "$DC/bin/silenthill.elf" $ARGS -n SILENTHILL_DC -s "${SH_DC_SERIAL:-SHDC-00001}" \
    -o "$CDI_OUT/$NAME.cdi"
if command -v wslpath >/dev/null 2>&1; then wslpath -w "$CDI_OUT/$NAME.cdi"; else echo "$CDI_OUT/$NAME.cdi"; fi
