# Silent Hill para Dreamcast

Port para Sega Dreamcast do *Silent Hill* (PlayStation, 1999), feito em cima do
**[sh1pc](https://github.com/SlickAmogus/sh1pc)** do SlickAmogus, o port multiplataforma baseado
na [decompilação do Silent Hill de PSX](https://github.com/shdecompilations/silent-hill-decomp)
(PsyCross + Claude). A lógica do jogo
é o código C original decompilado; o port troca a camada de hardware do PlayStation por código
nativo do Dreamcast (renderização no PowerVR, áudio na AICA, leitura do GD-ROM, VMU).

[English](README.md)

> **Nenhum dado do jogo está incluído.** Este repositório tem só o código-fonte. Para gerar um
> disco jogável você precisa da sua própria cópia do *Silent Hill* de PlayStation. A compilação
> lê os arquivos necessários da sua imagem de disco e os converte no seu computador.
> Este projeto não tem relação com a Konami.

## O que funciona

- O jogo inteiro: os 42 mapas, cenas no motor do jogo, inimigos, itens, menus.
- Vídeos (MDEC decodificado no SH-4) com o som.
- Música, efeitos (vozes do SPU do PS1 na AICA) e falas em CD-XA.
- Saída em 640×480 (o dobro da resolução do PS1 em cada eixo), filtro bilinear nas texturas 3D.
- VMU: saves com ícone (aparecem no menu da BIOS do Dreamcast) e imagem na telinha da VMU.
- Controle do Dreamcast; a tela de opções mostra os botões do Dreamcast.
- Roda no console e no [Flycast](https://github.com/flyinghead/flycast).

Ainda não feito: envelopes ADSR e reverb do SPU. Algumas cenas pesadas rodam abaixo de 30 FPS.

## Controles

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

## Disco do jogo necessário

A versão americana (NTSC-U) do *Silent Hill*, código **SLUS-00707** (testado com a v1.1).

O disco precisa ser uma imagem `.bin` única, com setores de 2352 bytes (o dump `.bin/.cue`
comum). O `build.sh` confere o código e recusa outras versões (PAL, Japão).

## Instalação

Tudo abaixo roda em Linux (Ubuntu/Debian) ou no Windows pelo
[WSL2](https://learn.microsoft.com/pt-br/windows/wsl/install) com Ubuntu. Testado com
KallistiOS v2.2.2 (commit `74faced4`, GCC 13.2.0), Ubuntu 24.04, Python 3.12.

Projetos usados:

| Projeto | O que é | Link |
|---|---|---|
| silent-hill-decomp | Código-fonte decompilado do *Silent Hill* | https://github.com/shdecompilations/silent-hill-decomp |
| sh1pc | Port multiplataforma sobre o qual este foi feito (`pc_port/`, `xbox_port/`, `src/` decompilado) | https://github.com/SlickAmogus/sh1pc |
| PsyCross | Camada de compatibilidade PsyQ (GTE), submódulo git | https://github.com/SlickAmogus/PsyCross |
| KallistiOS | SDK do Dreamcast e toolchain SH-4 | https://github.com/KallistiOS/KallistiOS |
| mkdcdisc | Gera a imagem `.cdi` | https://gitlab.com/simulant/mkdcdisc |

### 1. Pacotes do sistema

```sh
sudo apt update
sudo apt install build-essential texinfo libjpeg-dev libpng-dev libelf-dev git subversion \
                 python3 cmake wget meson ninja-build pkg-config libisofs-dev
```

### 2. KallistiOS e o toolchain do Dreamcast

```sh
sudo mkdir -p /opt/toolchains/dc
sudo chown -R "$USER" /opt/toolchains/dc
git clone https://github.com/KallistiOS/KallistiOS.git /opt/toolchains/dc/kos
git -C /opt/toolchains/dc/kos checkout v2.2.2     # ou 74faced4, o commit exato testado

# Compilador cruzado (sh-elf GCC 13.2); esta etapa demora
cd /opt/toolchains/dc/kos/utils/dc-chain
make

# O KallistiOS
cp /opt/toolchains/dc/kos/doc/environ.sh.sample /opt/toolchains/dc/kos/environ.sh
source /opt/toolchains/dc/kos/environ.sh
cd /opt/toolchains/dc/kos
make
```

Só o núcleo do KallistiOS é usado (nada de kos-ports). Mais detalhes:
[README do dc-chain](https://github.com/KallistiOS/KallistiOS/tree/master/utils/dc-chain) e a
[wiki do Dreamcast](https://dreamcast.wiki/Getting_Started_with_Dreamcast_development).

### 3. mkdcdisc

```sh
git clone https://gitlab.com/simulant/mkdcdisc.git ~/mkdcdisc
cd ~/mkdcdisc
meson setup builddir
meson compile -C builddir
sudo cp builddir/mkdcdisc /usr/local/bin/
```

### 4. Este repositório

```sh
git clone --recursive https://github.com/pedrobatistalopes/silent-hill-dreamcast.git
cd silent-hill-dreamcast
```

O `--recursive` baixa o PsyCross em `pc_port/PsyCross`. Se esquecer, o `build.sh` roda
`git submodule update --init` por você.

## Compilar

```sh
cd silent-hill-dreamcast
./build.sh "/caminho/para/Silent Hill (USA).bin"
```

No WSL2, os arquivos dos discos do Windows ficam em `/mnt/c/...` (por exemplo
`/mnt/c/Users/<você>/Downloads/Silent Hill (USA).bin`).

O resultado é `dc_port/build/cdi/silenthill.cdi` (cerca de 480 MB). O script:

1. confere a imagem do disco;
2. gera três pacotes de dados a partir dela em `dc_port/build/cdi/`: `DISC.PAK` (arquivos do
   jogo, ~80 MB), `XA.PAK` (falas, ~125 MB) e `FMV.PAK` (vídeos, ~200 MB). Eles só são gerados
   uma vez; apague-os para gerar de novo;
3. compila o jogo em `dc_port/bin/silenthill.elf`;
4. grava o `.cdi` com o mkdcdisc.

Opções (variáveis de ambiente): `KOS_BASE=/caminho/kos` se o KallistiOS não estiver em
`/opt/toolchains/dc/kos`, `MKDCDISC=/caminho/mkdcdisc`, `SH_DC_DATA=/pasta/de/saida`,
`FPS=1` (contador de FPS na tela), `DEBUG=1` (log na VMU, relatório de travamento na tela).

O disco sai sempre com o mesmo serial (`SHDC-00001`): o Flycast guarda uma VMU por serial,
então os saves continuam entre um build e outro.

## Jogar

- **Emulador:** abra o `.cdi` no Flycast.
- **Dreamcast:** grave o `.cdi` num CD-R (o console precisa aceitar MIL-CD) ou copie para um
  emulador de drive óptico (GDEMU, MODE etc.).

## Notas técnicas

Os detalhes internos do port (vídeo, áudio, memória, armadilhas do SH-4, profiling) estão em
[`dc_port/README.md`](dc_port/README.md).

## Licença

O código do port (`dc_port/`, `build.sh`) é GPL-3.0-or-later, como o sh1pc, o port em que
se baseia. Veja [`LICENSE`](LICENSE) e [`COPYRIGHT.md`](COPYRIGHT.md) para o que vale em cada
parte da árvore (o código decompilado não é nosso para licenciar). *Silent Hill* é marca
registrada da Konami.
