#!/usr/bin/env bash
# Roda dc_port/bin/silenthill.elf no Flycast (Windows, via WSL) e imprime o log
# do jogo.
#
#   ./dc_port/tools/flycast_log.sh [segundos]     (padrão: 30)
#   SHOTS="5 8 12" ./dc_port/tools/flycast_log.sh 20   # + screenshots da janela
#                                                      # em %TEMP%\sh-dc\shot_<t>s.png
#
# O Flycast 2.7 do Windows não expõe o SCIF (serial) nem um servidor GDB, mas
# grava a VMU emulada em disco. O jogo copia o anel de log para
# /vmu/a1/SHDCLOG a cada 5 s e no crash; este script lê esse arquivo da imagem
# da VMU depois que o emulador fecha.
#
# Usa uma CÓPIA isolada do Flycast em %TEMP%\sh-dc\flycast com emu.cfg e VMUs
# próprios; a instalação, a config e os saves do usuário não são tocados.
# No hardware com dcload o mesmo log sai direto no console do dc-tool.
set -eu

SECS="${1:-30}"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
DC="$(cd "$SCRIPT_DIR/.." && pwd)"
ELF="$DC/bin/silenthill.elf"
FLYCAST_SRC="${FLYCAST_SRC:-/mnt/c/Users/Pedro/Desktop/flycast/flycast-win64-2.7}"
MKDCDISC="${MKDCDISC:-$HOME/Dreamcast/mkdcdisc-main/builddir/mkdcdisc}"
SH_DC_SERIAL="${SH_DC_SERIAL:-SHDC-00001}"

WTMP_W="$(cmd.exe /c 'echo %TEMP%' 2>/dev/null | tr -d '\r')"
WTMP="$(wslpath -u "$WTMP_W")"
RUN="$WTMP/sh-dc"
FLY="$RUN/flycast"
mkdir -p "$FLY/data"

[ -f "$ELF" ] || { echo "sem $ELF -- rode build_dc.sh" >&2; exit 1; }

if [ ! -f "$FLY/flycast.exe" ] || [ "$FLYCAST_SRC/flycast.exe" -nt "$FLY/flycast.exe" ]; then
    cp "$FLYCAST_SRC/flycast.exe" "$FLY/"
    cp -r "$FLYCAST_SRC/mappings" "$FLY/" 2>/dev/null || true
fi
cp "$FLYCAST_SRC/emu.cfg" "$FLY/emu.cfg"
# FBEMU=1: mostra o framebuffer como o console (texto que a CPU escreve direto
# nele, ex.: a tela de travamento do build de debug, main_dc.c Dc_HangScreen).
[ "${FBEMU:-0}" = "1" ] && sed -i 's/^rend.EmulateFramebuffer = .*/rend.EmulateFramebuffer = yes/' "$FLY/emu.cfg"

# VMU limpa a cada execução: o log lido é desta execução e de nenhuma outra.
# KEEP_VMU=1 mantém a VMU (saves) da execução anterior.
if [ "${KEEP_VMU:-0}" != "1" ]; then
    rm -f "$FLY"/data/*vmu_save_A1.bin
fi

# O ELF exato desta execução, para resolver endereços do log (prof_report.sh,
# [FATAL]) mesmo depois de um novo build.
cp "$ELF" "$DC/build/last_run.elf"

echo "[run] CDI"
rm -f "$RUN/silenthill.cdi"
# DISC.PAK (dados do disco, gerado por mkdiscpack.py a partir do BIN do
# usuário) vai na raiz do CD, onde cd_dc.c o procura. Nunca entra no repo.
PACK="${DISC_PAK:-$RUN/DISC.PAK}"
PACKARG=""
if [ -f "$PACK" ]; then PACKARG="-f $PACK"; else echo "[run] sem $PACK: CD vazio"; fi
XAPACK="$(dirname "$PACK")/XA.PAK"
[ -f "$XAPACK" ] && PACKARG="$PACKARG -f $XAPACK"
FMVPACK="$(dirname "$PACK")/FMV.PAK"
[ -f "$FMVPACK" ] && PACKARG="$PACKARG -f $FMVPACK"
# Serial fixo: o Flycast guarda uma VMU por serial, e o padrão do mkdcdisc
# (hash do ELF) mudaria a cada build.
"$MKDCDISC" -N -e "$ELF" $PACKARG -n SILENTHILL_DC -s "$SH_DC_SERIAL" -o "$RUN/silenthill.cdi" >/dev/null

FLY_W="$(wslpath -w "$FLY")"
RUN_W="$(wslpath -w "$RUN")"

SHOT_CMD=""
if [ -n "${SHOTS:-}" ]; then
    rm -f "$RUN"/shot_*.png
    cp "$SCRIPT_DIR/shot.ps1" "$RUN/shot.ps1"
    SHOT_CMD="& '$RUN_W\\shot.ps1' -ProcId \$p.Id -Times '$(echo $SHOTS | tr ' ' ',')' -OutDir '$RUN_W'"
    # SERIALSHOT=1: captura a janela "Flycast Serial Output" em vez da do jogo.
    [ "${SERIALSHOT:-0}" = "1" ] && SHOT_CMD="$SHOT_CMD -Serial"
fi

echo "[run] Flycast ${SECS}s"
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "
\$p = Start-Process -FilePath '$FLY_W\\flycast.exe' -ArgumentList '$RUN_W\\silenthill.cdi' -WorkingDirectory '$FLY_W' -PassThru
\$t0 = Get-Date
$SHOT_CMD
\$left = $SECS - ((Get-Date) - \$t0).TotalSeconds
if (\$left -gt 0) { Start-Sleep -Milliseconds ([int](\$left * 1000)) }
[void]\$p.CloseMainWindow()
if (-not \$p.WaitForExit(15000)) { Stop-Process -Id \$p.Id -Force; 'flycast: forced stop' }
" | tr -d '\r'

VMU="$(ls -t "$FLY"/data/*vmu_save_A1.bin 2>/dev/null | head -1)"
[ -n "$VMU" ] || { echo "nenhuma imagem de VMU A1 gravada pelo Flycast"; exit 1; }
echo "[run] log de $(basename "$VMU")"
echo "------------------------------------------------------------------"
python3 "$SCRIPT_DIR/vmu_extract.py" "$VMU" SHDCLOG
