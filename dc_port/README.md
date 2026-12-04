# Silent Hill — Dreamcast (KallistiOS)

Port do Silent Hill (PS1, USA) para o **Sega Dreamcast**, feito com o
**KallistiOS (KOS)**. O jogo roda nativo no console, compilado a partir deste
decomp, sem emulação de PlayStation. Segue o molde dos ports de console
(`xbox_port/`, `n64_port/` na branch `origin/n64-port`): o código do jogo em
`src/` é compartilhado, o PC port fornece as partes portáveis, e este
diretório implementa o HAL. O Dreamcast é **SH-4 little-endian, 32 bits** — o
mesmo modelo de dados do Xbox (i386) — então os caminhos `SH_XBOX_PORT` +
`SH_PC_PORT` valem aqui. O que é só do DC fica atrás de `SH_DC_PORT`.

**Nenhum dado do jogo vem no repositório.** Os pacotes de dados, áudio e vídeo
são gerados a partir do BIN do **seu** disco original, e o CDI final é montado
na sua máquina.

## Gerar o CDI a partir do seu disco

Forma rápida: `./build.sh "Silent Hill (USA).bin"` na raiz do repositório faz todos os
passos abaixo e grava `dc_port/build/cdi/silenthill.cdi` (veja `README.pt-BR.md`).

### O que precisa

- **KallistiOS** com o toolchain `sh-elf` instalado e o `environ.sh` do KOS
  (o `build_dc.sh` procura em `~/Dreamcast/sdk/kos`; outro lugar: exporte
  `KOS_BASE` antes).
- **mkdcdisc** (gera o CDI). O `make_cdi.sh` procura em
  `~/Dreamcast/mkdcdisc-main/builddir/mkdcdisc`; outro lugar: `MKDCDISC=...`.
- **Python 3** (as ferramentas usam só a biblioteca padrão).
- O **BIN do Silent Hill (USA)** extraído do seu disco (imagem BIN/CUE,
  setores de 2352 bytes).
- Linux ou WSL. O `make_cdi.sh` grava em `%TEMP%\sh-dc` do Windows (WSL);
  no Linux puro, troque a pasta `RUN` no início do script.

### Passo a passo

```
BIN="Silent Hill (USA).bin"
OUT=/caminho/para/sh-dc            # make_cdi.sh usa %TEMP%\sh-dc no WSL

# 1. Dados do jogo (setores dos arquivos, ~80 MB)
python3 dc_port/tools/mkdiscpack.py "$BIN" "$OUT/DISC.PAK" --dirs ALL
# 2. Falas (CD-XA, separadas por canal, ~125 MB)
python3 dc_port/tools/mkxapack.py   "$BIN" "$OUT/XA.PAK"
# 3. Cutscenes (quadros MDEC + som já intercalados, ~200 MB)
python3 dc_port/tools/mkfmvpack.py  "$BIN" "$OUT/FMV.PAK"

# 4. Compilar o jogo -> dc_port/bin/silenthill.elf
./dc_port/build_dc.sh

# 5. Montar o CDI (ELF + os três pacotes) -> $OUT/silenthill.cdi
./dc_port/tools/make_cdi.sh silenthill
```

O CDI tem ~480 MB e cabe num CD-R. Grave como disco de dados (MIL-CD,
self-boot) ou use num drive óptico emulado; também roda no Flycast.

Opções do `build_dc.sh`:

| | |
|---|---|
| `FPS=1` | contador de FPS no canto da tela |
| `DEBUG=1` | log na VMU, vigia de travamento na tela e status na telinha da VMU |
| `DEBUG=1 PROF=<s>` | profiler por amostragem a partir de `s` segundos |

O CDI sai sempre com o mesmo serial (`SHDC-00001`): o Flycast guarda uma VMU
por serial, então os saves continuam entre um build e outro.

## Estado

| Passo | Estado |
|---|---|
| 1 — gate de compilação (sh-elf-gcc) | **feito** |
| 2 — ELF linkado, `MainLoop`, log | **feito** |
| 3 — `gpu_pvr.c` (PowerVR) | **feito**: 640×480, lista translúcida em ordem de OT |
| 4 — disco, controle, VMU | **feito**: `DISC.PAK`, controle maple, saves e imagem na VMU |
| 5 — 42 mapas com `SH_STATIC_MAPS` | **feito** |
| 6 — AICA, XA, FMV | **feito**: SPU no AICA, falas XA (`XA.PAK`), cutscenes (`FMV.PAK`); falta ADSR e reverb |

Testado em Dreamcast real: boot, abertura, cutscenes e jogo a partir do beco.

### Em relação ao PS1

- **Resolução 640×480** (o PS1 desenha em 320×240): o dobro em cada eixo.
- **Cutscenes com filtro bilinear** ao ampliar o vídeo de 320×208.
- **Saves na VMU**, com ícone, e uma **imagem do jogo na telinha da VMU**.
- **Controle do Dreamcast**, com a tela de opções mostrando os botões dele.

### Saves na VMU

O `mcard_xbox.c` emula um memory card PS1 como imagem de 128 KB, que não cabe
numa VMU (~100 KB livres). A imagem fica em `/ram/0.MCD` durante o jogo; a
VMU da porta A guarda `/vmu/a1/SHSAVE` (cabeçalho VMS, aparece no menu da
BIOS) com o bloco de diretório e só os blocos PS1 em uso. No boot o arquivo
volta para `/ram/0.MCD`; depois de cada escrita do jogo, com 1 s de folga, o
monitor grava a VMU de novo (`src/savefs_dc.c`). Só o canal 0 existe: os
outros respondem "não conectado" e não ocupam RAM.

A telinha da VMU mostra `src/vmu_lcd_img.h` (48×32, 1 bit), gerado por
`tools/mkvmulcd.py` a partir de um PNG; o jogo redesenha em toda VMU que
aparecer (`src/pad_dc.c`).

### Controle

| Dreamcast | PS1 | Função |
|---|---|---|
| A | Cross | ação / confirmar |
| B | Circle | lanterna |
| X | Square | correr |
| Y | Select | itens e armas |
| gatilho R | R2 | mirar |
| gatilho L | L2 | olhar |
| Start | Start | pausa / pular cena |
| L + Start | Triangle | mapa |
| C / Z | L1 / R1 | passo lateral (controles que têm) |

`src/pad_dc.c`. A tela de controles das opções desenha os ícones do Dreamcast
no lugar dos do PlayStation (`src/screens/options/options.c`, `SH_DC_PORT`).

### Hardware real

O Flycast não gera address error em acesso desalinhado. No console, o
primeiro teste travou no beco do início: `RotTransPers` grava o SXY (32 bits)
num `DVECTOR` local que o GCC alinha em 2. Corrigido na fonte
(`vw_calc.c`), e `src/crash_dc.c` agora emula qualquer `mov.w`/`mov.l`/
`fmov.s` desalinhado byte a byte (também em delay slot) e segue, em vez de
parar. O build `DEBUG=1` mostra na telinha da VMU quantos acessos foram
emulados e em quais PCs, para corrigir os que sobrarem na fonte; quando o
jogo para de desenhar por 5 s, ele escreve o relatório (PC, pilha, fim do
log) direto na tela.

## Vídeo (passo 3, `src/gpu_pvr.c`)

- **Ordem**: tudo na lista translúcida com autosort desligado (presort =
  ordem de submissão = ordem do OT) e profundidade `ALWAYS`.
- **Texturas**: página PSX de 4 bits → PAL4 twiddled (32 KB), 8 bits → PAL8
  (64 KB), 16 bits → ARGB1555 (128 KB), todas na VRAM da PVR
  (`pvr_mem_malloc`), montadas a partir da VRAM PSX emulada e invalidadas
  pelas escritas nela (`psx_vram.c` → `GpuPvr_VramWritten`).
- **Paletas**: por frame na RAM de paletas (1024 × ARGB1555): CLUTs de 4 bits
  em bancos de 16 a partir de baixo, de 8 bits em bancos de 256 a partir de
  cima. O que não couber cai para página ARGB1555 decodificada pela CLUT.
  Nada escreve VRAM de textura ou paleta antes de o frame anterior terminar de
  renderizar.
- **Blend**: ABR 0/1/3 diretos; ABR 2 (B−F) aproximado por B·(1−2F)
  (`SUB_GAIN`: no chão escuro onde o sangue cai fica perto da subtração).
  Semitransparência vale para o prim inteiro (bit STP por texel ainda não).
- **Sem flash preto**: frame sem nada submetido (portas, menus, mensagens)
  não apresenta — a cena da PVR fica aberta e a tela mantém a imagem anterior
  (`heldEmpty` em `[FRAME]`). Freeze-frame: cópia do front buffer para uma
  textura RGB565 1024×512 (`[FREEZE] capture`).
- **Quads** vão como uma faixa de 4 vértices (a ordem do quad PSX), não 6.
- **Orçamento por frame**: o que cabe no buffer de vértices; o resto do
  frame é descartado em vez de estourar a memória de parâmetros da PVR.
- **Ainda não**: scissor (a PVR recorta em tiles de 32×32).

`SHOTS="9 15" ./dc_port/tools/flycast_log.sh 20` grava capturas da janela do
Flycast em `%TEMP%\sh-dc\shot_<t>s.png` (`tools/shot.ps1`).

### Dados do disco (adiantado do passo 4)

`tools/mkdiscpack.py` (cópia little-endian do do N64) gera `DISC.PAK` com os
setores de todos os diretórios menos XA (77,8 MB), a partir do BIN do
usuário; `flycast_log.sh` o coloca na raiz do CDI e `src/cd_dc.c` o lê de
`/cd/DISC.PAK`. O pacote nunca entra no repositório.

```
python3 dc_port/tools/mkdiscpack.py "Silent Hill (USA).bin" "$TEMP/sh-dc/DISC.PAK" --dirs ALL
```

## Desempenho (Flycast, rua do map0_s00)

~34 ms por frame (~29 fps); números do Flycast são indicação relativa, a
confirmar no hardware. O que mais pesou e foi resolvido:

- leitura do disco por setor (pacote desalinhado): picos de 9 fps;
- log pela serial na thread do jogo (~5 ms por linha): quedas em caixas de
  texto; agora filtrado e drenado por uma thread de baixa prioridade;
- paletas reescritas todo frame com espera pela PVR: cache de paletas;
- divisões de 64 bits no relógio de profiling e medição por prim.

Restam a GTE em software (~20%), a montagem de vértices do `gpu_xbox.c` e o
envio à PVR. `DEBUG=1 PROF=<s>` liga o profiler por amostragem;
`tools/prof_report.sh` resolve as funções contra `build/last_run.elf`.

## Build e execução

```
./dc_port/dc_gate.sh              # só compila (gate); log em dc_port/build/gate.log
./dc_port/build_dc.sh             # gate + link -> dc_port/bin/silenthill.elf
DEBUG=1 ./dc_port/build_dc.sh     # idem, com log copiado para a VMU
./dc_port/tools/flycast_log.sh 50 # roda 50 s no Flycast e imprime o log (build DEBUG)
```

`build_dc.sh` mostra o `sh-elf-size` e o heap que sobra dos 16 MB. Se o link
falhar, lista os símbolos indefinidos agrupados por número de referências (a
superfície de HAL que falta), como o `build_n64.sh`.

## Memória (passo 2)

| | |
|---|---|
| `.text` + `.rodata` | 1,00 + 0,64 MB |
| `.data` | 0,13 MB |
| `.bss` | 4,80 MB |
| imagem carregada | 6,6 MB (0x8C010000..) |
| heap disponível | 9,2 MB estático; ~7,0 MB livres medidos no boot |

Dois cortes em relação ao Xbox:

- **Tabelas twin do PGXP** (`PsyX_GTE.cpp`): compiladas de uma cópia com
  `TWIN_BITS 10` em vez de 14 (o mesmo corte do `Makefile.nxdk`), −2,4 MB.
  Com `USE_PGXP=0` elas não servem a nada. O gate falha se o define mudar.
- **Mixer de SPU do Xbox** (`audio_xbox.c`, 3,6 MB de PCM decodificado + SPU
  RAM + reverb) não é linkado. `src/game/spu_dc.c` implementa o libspu na
  AICA: o ADPCM do PS1 vira PCM16 na RAM de som (16 bytes -> 56 bytes) e as 24
  vozes tocam em canais da AICA (`src/aica_dc.c`).

## Decisões e armadilhas do SH-4

- **Acesso desalinhado trava** (address error), ao contrário do x86 e do
  Flycast. O handler (`src/crash_dc.c`) emula `mov.w`/`mov.l`/`fmov.s` e
  segue; o que não sabe emular ele registra (PC, endereço TEA, registradores,
  endereços de retorno na pilha: `sh-elf-addr2line -f -e
  dc_port/bin/silenthill.elf <addr>`). O GCC só converte uma leitura em bytes
  quando *prova* o desalinhamento; ponteiros vindos de dados do disco (IPD,
  ILM, TIM, DMS, VAB) viram `mov.l` e travam.
- **Endereço PSX cru não falha sozinho**: 0x8019xxxx é P1 sobre a ROM de boot
  (a RAM é 0x8C000000) — leitura devolve bytes da BIOS, escrita some. O UBC
  vigia 0x80000000–0x801FFFFF nos dois canais (máscara de 20 bits). Uma
  auditoria estática dos literais do binário não achou acesso direto; o que
  sobra são endereços lidos de dados em tempo de execução.
- **Pilha**: o `MainLoop` roda numa thread própria de 256 KB (o `main()` do
  KOS tem 64 KB). Maior frame isolado: 4 KB (`-fstack-usage`, `.su` em
  `build/gate/`). O pico real é medido (pintura da pilha) e logado como
  `[STACK]`.
- **Relógio**: `ShDc_TimeNs()` é o relógio do jogo (`GsGetCumulativeQ12` →
  dt do `MainLoop`, vcount). `ShDc_CycleCounter()` devolve tempo de parede em
  unidades de 733 MHz só para o profiling e os orçamentos de 4/8 ms do Xbox
  (`Sd_TaskPoolDrain`, streaming do `world_draw.c`); não é contagem de ciclos.
- **Colisão de símbolo**: o jogo define `timer_count` (`smf_main.c`), que o
  KOS também define. As TUs do jogo compilam com
  `-Dtimer_count=SmfTimerCount`.
- **Firewall de includes**: TUs do jogo não veem o KOS (`kernel.h` do psyq
  colide). HAL em `src/`, código do lado do jogo em `src/game/`.

## Log

`SH_DBG` escreve no stdout (dbgio do KOS → console do dcload no hardware) e
num anel de 64 KB na RAM. O Flycast 2.7 do Windows não expõe nem o serial nem
um servidor GDB, mas persiste a VMU. Só em build de debug (`DEBUG=1
./dc_port/build_dc.sh`, define `SH_DC_DEBUG`) o anel vai para
`/vmu/a1/SHDCLOG` (primeiros 8 KB do boot + últimos 40 KB) a cada
`SH_DC_VMU_LOG_PERIOD` s (30) e no crash. Build release nunca escreve log na
VMU. O monitor que faz isso roda acima da prioridade do jogo (dorme quase
sempre; abaixo dela não rodava durante a espera ativa de vblank).
`tools/flycast_log.sh` usa uma cópia isolada do Flycast em `%TEMP%\sh-dc`
(config e VMUs próprias) e `tools/vmu_extract.py` lê o arquivo da imagem.

## Layout

```
dc_port/
  dc_gate.sh            lista de fontes + flags (fonte única); objetos em build/gate
  build_dc.sh           gate + link + tamanho (FPS=1, DEBUG=1, PROF=<s>)
  include/inline_c.h    MFC2/MTC2/CTC2/CFC2/NCLIP da GTE inline
  src/main_dc.c         entrada, thread do jogo, relógios, vigia de travamento
  src/crash_dc.c        exceções, emulação de acesso desalinhado, UBC
  src/sh_log_dc.c       SH_DBG, anel de log, dump na VMU
  src/stubs_dc.c        o que ainda é vazio no lado KOS
  src/sdl_compat_dc.c   SDL_GetTicks & cia sobre os timers do KOS
  src/savefs_dc.c       cartão de memória: /ram/0.MCD <-> /vmu/a1/SHSAVE
  src/pad_dc.c          controle maple -> buffer de pad PS1; imagem na VMU
  src/vmu_lcd_img.h     imagem 48x32 da telinha da VMU (tools/mkvmulcd.py)
  src/cd_dc.c           leitura de setores do DISC.PAK
  src/gpu_pvr.c         backend PowerVR (+ quadros de vídeo, contador de FPS)
  src/gte_fast_dc.inc   RTPS/RTPT (FPU) e MVMVA rápidos da GTE
  src/aica_dc.c         canais da AICA para as vozes do SPU
  src/xa_dc.c           falas CD-XA do XA.PAK (snd_stream)
  src/fmv_dc.c          cutscenes do FMV.PAK
  src/mdec_dc.c         decodificador MDEC (STR) para o SH-4
  src/prof_dc.c         profiler por amostragem (debug)
  src/game/stubs_game_dc.c  CD/pad/registro de mapas (lado jogo)
  src/game/spu_dc.c     libspu sobre a AICA
  tools/                mkdiscpack.py, mkxapack.py, mkfmvpack.py, mkvmulcd.py,
                        make_cdi.sh, flycast_log.sh, vmu_extract.py, prof_report.sh
```
