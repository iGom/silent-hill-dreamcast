#!/usr/bin/env bash
# Passo 1: compila toda a árvore do jogo para o SH4 do Dreamcast (sh-elf-gcc).
#
#   ./dc_port/dc_gate.sh             # árvore inteira
#   ./dc_port/dc_gate.sh src/main    # só uma subárvore
#   SH_OPT='-O2' ./dc_port/dc_gate.sh
#
# Gera objetos de verdade (nunca -fsyntax-only, que dá "limpo" com header faltando).
# O mesmo script é a fonte única da lista de fontes e das flags; o build do ELF
# (passo 2) chama este gate e linka build/gate/*.o.
#
# Base: o gate do N64 (origin/n64-port:n64_port/n64_gate.sh), MENOS a parte de
# endianness. O SH4 com -ml é little-endian, 32 bits (ponteiro/long = 4), o
# mesmo modelo de dados do Xbox (i386) -- por isso SH_XBOX_PORT + SH_PC_PORT
# são os caminhos corretos e nenhum caminho big-endian (SH_N64_PORT /
# SH_XBOX360_PORT) pode ser herdado.
set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DECOMP="$(cd "$SCRIPT_DIR/.." && pwd)"
PCPORT="$DECOMP/pc_port"
PSYCROSS="$PCPORT/PsyCross"
if [ -z "${KOS_BASE:-}" ]; then
    for d in /opt/toolchains/dc/kos "$HOME/Dreamcast/sdk/kos"; do
        [ -f "$d/environ.sh" ] && { KOS_BASE="$d"; break; }
    done
fi
KOS_BASE="${KOS_BASE:-/opt/toolchains/dc/kos}"

CC="${CC:-sh-elf-gcc}"
CXX="${CXX:-sh-elf-g++}"
command -v "$CC" >/dev/null 2>&1 || export PATH="/opt/toolchains/dc/sh-elf/bin:$PATH"
command -v "$CC" >/dev/null 2>&1 || { echo "sem $CC no PATH" >&2; exit 1; }

OUT="$SCRIPT_DIR/build/gate"
LOG="$SCRIPT_DIR/build/gate.log"
WARNLOG="$SCRIPT_DIR/build/gate_warnings.log"
mkdir -p "$OUT"; : > "$LOG"; : > "$WARNLOG"
# Não é incremental: limpar evita linkar objeto de fonte apagada/renomeada.
rm -f "$OUT"/*.o "$OUT"/*.su "$OUT"/*.fail "$OUT"/*.warn

DEFS="-DSH_DC_PORT -DSH_XBOX_PORT -DSH_PC_PORT -DSH_STATIC_MAPS"
DEFS="$DEFS -DVER_USA -DSKIP_ASM -DUSE_PGXP=0"
# newlib bare-metal não tem <dirent.h> utilizável: desliga o resolvedor
# case-insensitive de arquivos soltos em fsqueue_3.c (console não precisa).
DEFS="$DEFS -DSH_NO_DIRENT"
# PsyX_render.h exige um renderer só para typedef de TextureID/ShaderID.
# RENDERER_OGL sem USE_GLAD não puxa nenhum header GL.
DEFS="$DEFS -DRENDERER_OGL"
CDEFS="-Dstatic_assert=_Static_assert"
# Símbolos do jogo com o mesmo nome de símbolos do KOS. Só as TUs do jogo veem
# o rename; o HAL continua vendo o nome do KOS.
GAME_RENAMES="-Dtimer_count=SmfTimerCount"

# Firewall de includes: TUs do jogo NÃO veem o KOS (kernel.h/sys/ioctl.h do
# psyq colidem por nome). TUs de HAL em dc_port/src (fora de src/game) veem o
# KOS primeiro e não veem o psyq_compat antes dele.
INCS="-I$SCRIPT_DIR/include -I$PCPORT/include -I$PCPORT/include/psyq_compat -I$PCPORT/src
      -I$DECOMP/include -I$DECOMP/include/decomp
      -I$PSYCROSS/include/psx -I$PSYCROSS/include
      -I$DECOMP/xbox_port/include"
HAL_INCS="-I$KOS_BASE/include -I$KOS_BASE/kernel/arch/dreamcast/include
      -I$KOS_BASE/addons/include
      -I$SCRIPT_DIR/include -I$PCPORT/include
      -I$DECOMP/xbox_port/include
      -I$DECOMP/include -I$DECOMP/include/decomp
      -I$PSYCROSS/include/psx -I$PSYCROSS/include
      -D_arch_dreamcast -D_arch_sub_pristine -D__DREAMCAST__"

WARN="-Wno-implicit-function-declaration -Wno-implicit-int
      -Wno-incompatible-pointer-types -Wno-int-conversion
      -Wno-pointer-to-int-cast -Wno-int-to-pointer-cast
      -Wno-sign-compare -Wno-unused-variable -Wno-unused-function
      -Wno-missing-braces -Wno-parentheses -Wno-return-type -Wno-pointer-sign
      -Wno-builtin-declaration-mismatch"

# Baseline do KOS (environ_dreamcast.sh): SH4 little-endian, FPU single.
TARGETFLAGS="-ml -m4-single -mfsrra -mfsca -matomic-model=soft-imask -ftls-model=local-exec"
TARGETFLAGS="$TARGETFLAGS -ffunction-sections -fdata-sections -std=gnu17 -g"
# Sempre: o decomp faz type-punning e depende de overflow com sinal "wrap".
TARGETFLAGS="$TARGETFLAGS -fno-strict-aliasing -fwrapv"
# .su por objeto: tamanho de frame de cada função, para dimensionar a pilha.
TARGETFLAGS="$TARGETFLAGS -fstack-usage"
TARGETFLAGS="$TARGETFLAGS ${SH_OPT:-}"
CXXFLAGS="$(echo "$TARGETFLAGS" | sed 's/-std=gnu17/-std=gnu++17/')"

# Fontes do xbox_port/src que puxam nxdk/Win32 (ou que o DC substitui) --
# compilados direto de lá os que são portáveis, para os consoles não divergirem.
XBOX_EXCLUDE="cd_xbox.c dbg_overlay_xbox.c crash_xbox.c dsound_bridge.c dsound_xbox.c
      main_xbox.c fmv_xbox.c fs_xbox.c fs_path_xbox.c xa_xbox.c gpu_nv2a.c net_xbox.c
      pad_xbox.c sh_log_xbox.c sdl_compat_xbox.c msvc_compat.c
      ra_xbox.c ra_badge_xbox.c ra_browser_xbox.c pdclib_print_fp.c
      audio_xbox.c"

collect_srcs() {
    local root="${1:-}"
    if [ -n "$root" ]; then
        find "$DECOMP/$root" -name '*.c' -o -name '*.cpp'
        return
    fi
    find "$DECOMP/src/main" -maxdepth 1 -name '*.c' ! -name 'main.c' ! -name 'memcpy.c'
    find "$DECOMP/src/bodyprog" -name '*.c' ! -name 'bodyprog_80032D1C.c' ! -name 'text_draw_jp.c'
    find "$DECOMP/src/screens" -name '*.c' ! -name 'hp_safe1.c' ! -name 's__safe2.c'
    local excl="main_pc pc_combat pc_console_cmd pc_crash pc_quicksave dbg_overlay
                warning_screen hires_override fs_pc dll_loader map_overlay_loader
                map_registry xa_player control_style pc_mouse_cursor combat_target
                miniz tex_pack map7_s03_boss_motion
                dds_load dll_security pc_plugins texpack_lazy
                pc_binds pc_bind_panel pc_confirm_dialog pc_freecam_hud pc_quick_options
                pc_rando_settings pc_ui_sound pc_discord pc_discord_ipc
                pc_retroachievements pc_ra_browser pc_ra_http pc_ra_toast
                xa_player_software xa_player_dispatch
                pc_modern_depth pc_modern_mesh pc_modern_shader pc_modern_vertex"
    local pat=""
    for f in $excl; do pat="$pat ! -name $f.c"; done
    find "$PCPORT/src" -maxdepth 1 -name '*.c' $pat
    find "$PCPORT/src/stubs" -name '*.c' ! -name 'map_overlay_stub.c'
    find "$PCPORT/src/fmv" -maxdepth 1 -name 'mdec.c' -o -maxdepth 1 -name 'str_demux.c'
    # Mapas: cada um compilado com seus defines; os 42 vão linkados juntos
    # (SH_STATIC_MAPS). map0_s00 entra sem prefixo; os outros recebem o
    # prefixo <mapa>_ em todo símbolo global definido (ver prefix_maps).
    local m
    for m in $MAPS; do
        find "$DECOMP/src/maps/$m" -name '*.c' | sed "s/\$/|$m/"
        ls "$PCPORT/build_gen/extracted_data/${m}_extracted_data.c" 2>/dev/null | sed "s/\$/|$m/"
    done
    find "$SCRIPT_DIR/src" -name '*.c' 2>/dev/null
    for f in "$DECOMP"/xbox_port/src/*.c "$DECOMP"/xbox_port/src/*.cpp; do
        case " $(echo $XBOX_EXCLUDE) " in
            *" $(basename "$f") "*) ;;
            *) echo "$f" ;;
        esac
    done
    echo "$PSYCROSS/src/psx/inline_c.c"
    echo "$PSYCROSS/src/psx/libgte.c"
    echo "$PSYCROSS/src/psx/abs.c"
    echo "$GTE_COPY"
}

# PsyX_GTE.cpp compilado de uma cópia com as tabelas "twin" do PGXP reduzidas
# de 16384 para 1024 entradas (mesmo corte do xbox_port/Makefile.nxdk). São
# 2,4 MB de BSS que só servem à reprojeção do PGXP, que aqui é USE_PGXP=0.
# Falha se o upstream renomear o define, em vez de voltar a 2,4 MB em silêncio.
GTE_COPY="$SCRIPT_DIR/build/gte/PsyX_GTE.cpp"
mkdir -p "$(dirname "$GTE_COPY")"
grep -q '^#define TWIN_BITS 14$' "$PSYCROSS/src/gte/PsyX_GTE.cpp" || {
    echo "PsyX_GTE.cpp: o define TWIN_BITS mudou; atualize dc_gate.sh" >&2; exit 1; }
# Os auxiliares de saturação/flag da GTE (BOUNDS, LIM, Lm_*, A1..A3, F,
# gte_shift, gte_divide) são funções externas que o GCC não embute: cada vértice
# do RTPS pagava dezenas de chamadas (~15% do quadro com inimigos na tela).
# Viram static always_inline na cópia; LIM continua exportado (inline_c.c usa).
GTE_INL='static inline __attribute__((always_inline))'
sed -e 's/^#define TWIN_BITS 14$/#define TWIN_BITS 10/' \
    -e "s/^inline long long gte_shift(/$GTE_INL long long gte_shift(/" \
    -e "s/^int LIM(int value/$GTE_INL int LIM_i(int value/" \
    -e 's/\bLIM(/LIM_i(/g' \
    -e 's/^int GTE_RotTransPers(int idx, int lm)$/static int GTE_RotTransPers_Ref(int idx, int lm)/' \
    -e "s|^int GTE_operator(int op)$|#include \"$SCRIPT_DIR/src/gte_fast_dc.inc\"\nstatic int GTE_operator_Impl(int op)|" \
    -E -e "s/^(int|unsigned int|long long) (BOUNDS|gte_divide|A1|A2|A3|Lm_[A-Za-z0-9_]+|F)\(/$GTE_INL \1 \2(/" \
    "$PSYCROSS/src/gte/PsyX_GTE.cpp" > "$GTE_COPY"
echo 'int LIM(int value, int max, int min, unsigned int flag) { return LIM_i(value, max, min, flag); }' >> "$GTE_COPY"
grep -q 'LIM_i(int value' "$GTE_COPY" && grep -q "$GTE_INL int BOUNDS(" "$GTE_COPY" || {
    echo "PsyX_GTE.cpp: o inline dos auxiliares da GTE não casou; atualize dc_gate.sh" >&2; exit 1; }
# RTPS/RTPT: caminho rápido bit-exato do DC (src/gte_fast_dc.inc), ~23% do
# quadro no beco da introdução; o original vira GTE_RotTransPers_Ref.
grep -q 'GTE_RotTransPers_Ref(int idx' "$GTE_COPY" && grep -q 'gte_fast_dc.inc' "$GTE_COPY" &&
    grep -q '^static int GTE_operator_Impl(int op)$' "$GTE_COPY" || {
    echo "PsyX_GTE.cpp: o gancho do RTPS rápido não casou; atualize dc_gate.sh" >&2; exit 1; }

MAPS="${SH_DC_MAPS:-$(ls "$DECOMP/src/maps" | grep -E '^map[0-9]_s[0-9]{2}$')}"
MAPRAW="$SCRIPT_DIR/build/mapraw"
rm -rf "$MAPRAW"

# map4_s02 -> MAP4_S02
mapdef() { echo "$1" | sed 's/map/MAP/; s/_s/_S/'; }

compile_one() {
    local f="${1%%|*}" map="" obj EXTRA="" USE_INCS INLINEFLAG TOOL FLAGS LANGDEFS err
    case "$1" in *"|"*) map="${1##*|}" ;; esac
    if [ -n "$map" ]; then
        EXTRA="-D$(mapdef "$map") -DSH_MAP_NAME=$map"
        if [ "$map" = "map0_s00" ]; then
            obj="$OUT/$(echo "${f#$DECOMP/}" | tr '/' '_').o"
        else
            obj="$MAPRAW/$map/$(basename "${f%.c}").o"
            mkdir -p "$MAPRAW/$map"
        fi
    else
        obj="$OUT/$(echo "${f#$DECOMP/}" | tr '/' '_').o"
    fi
    case "$f" in
        "$GTE_COPY") EXTRA="-I$PSYCROSS/src/gte" ;;
    esac
    case "$f" in
        "$SCRIPT_DIR"/src/game/*) USE_INCS="$INCS $GAME_RENAMES"; INLINEFLAG="-fgnu89-inline" ;;
        "$SCRIPT_DIR"/src/*)      USE_INCS="$HAL_INCS";           INLINEFLAG="" ;;
        *)                        USE_INCS="$INCS $GAME_RENAMES"; INLINEFLAG="-fgnu89-inline" ;;
    esac
    case "$f" in
        *.cpp) TOOL="$CXX"; FLAGS="$CXXFLAGS"; LANGDEFS=""; INLINEFLAG="" ;;
        *)     TOOL="$CC";  FLAGS="$TARGETFLAGS"; LANGDEFS="$CDEFS" ;;
    esac
    case "$f" in
        */stb_image_impl.c) EXTRA="$EXTRA -w" ;;
    esac
    if err=$("$TOOL" $FLAGS $INLINEFLAG $DEFS $LANGDEFS $USE_INCS $WARN $EXTRA -c "$f" -o "$obj" 2>&1); then
        [ -n "$err" ] && printf '########## %s\n%s\n' "$f" "$err" > "$obj.warn"
        echo PASS
    else
        printf '########## %s\n%s\n' "$f" "$err" > "$obj.fail"
        echo FAIL
    fi
}
export -f compile_one mapdef
export OUT MAPRAW DECOMP SCRIPT_DIR GTE_COPY PSYCROSS INCS HAL_INCS GAME_RENAMES CC CXX \
       CXXFLAGS TARGETFLAGS CDEFS DEFS WARN

JOBS="${JOBS:-$(nproc)}"
RESULTS=$(collect_srcs "${1:-}" | grep -v '^$' | xargs -d '\n' -P "$JOBS" -I{} bash -c 'compile_one "$1"' _ {})
pass=$(echo "$RESULTS" | grep -c PASS)
fail=$(echo "$RESULTS" | grep -c FAIL)
find "$OUT" "$MAPRAW" -name '*.fail' -exec cat {} + > "$LOG" 2>/dev/null
find "$OUT" "$MAPRAW" -name '*.warn' -exec cat {} + > "$WARNLOG" 2>/dev/null
find "$OUT" "$MAPRAW" \( -name '*.fail' -o -name '*.warn' \) -delete 2>/dev/null

# Prefixo por mapa (molde: xbox_port/tools/gen_map_syms.sh). Cada mapa traz
# sua cópia do código compartilhado de IA/partículas/jogador, então os mesmos
# nomes se repetem em todos. Todo símbolo global DEFINIDO nos objetos do mapa
# vira <mapa>_<nome>; aplicar a mesma lista a todos os objetos do mapa
# renomeia definições e referências internas juntas, e as referências ao
# código compartilhado (indefinidas no mapa) ficam intactas. No SH-ELF todo
# nome C ganha '_' na frente: _foo -> _map1_s00_foo.
prefixed=0
if [ "$fail" -eq 0 ] && [ -d "$MAPRAW" ]; then
    for d in "$MAPRAW"/*/; do
        m=$(basename "$d")
        sh-elf-nm --extern-only --defined-only "$d"*.o 2>/dev/null \
            | awk -v m="$m" 'NF==3 && $3 ~ /^_/ { print $3, "_" m "_" substr($3, 2) }' \
            | sort -u > "$d/$m.syms"
        for o in "$d"*.o; do
            sh-elf-objcopy --redefine-syms="$d/$m.syms" "$o" "$OUT/map_${m}__$(basename "$o")"
        done
        prefixed=$((prefixed+1))
    done
fi

echo "=========================================="
echo " SH4 (Dreamcast) compile gate  [$CC]"
echo "   passed : $pass"
echo "   failed : $fail"
echo "   total  : $((pass+fail))"
echo "   maps prefixed : $prefixed (+ map0_s00 unprefixed)"
echo "=========================================="
if [ "$fail" -gt 0 ]; then
    echo
    echo "Top error kinds:"
    grep -h "error:" "$LOG" | sed 's/.*error: //' \
        | sed "s/'[^']*'/'X'/g; s/\"[^\"]*\"/\"X\"/g" | sort | uniq -c | sort -rn | head -20
    echo
    echo -n "Files with errors: "; grep -c "^##########" "$LOG"
    echo "Full log: $LOG"
    exit 1
fi
