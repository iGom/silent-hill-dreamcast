/*
 * aica_dc.c - KOS side of the SPU backend (dc_port/src/game/spu_dc.c).
 *
 * The game's 24 SPU voices play on 24 AICA channels reserved from the KOS
 * stream driver, so a later snd_stream (XA) still gets channels of its own.
 * Commands go through the driver's queue (AICA_CMD_CHAN): the ARM side owns
 * the channel registers, and writing them from the SH4 behind its back would
 * race its position polling.
 */
#include <kos.h>
#include <dc/sound/sound.h>
#include <dc/sound/sfxmgr.h>
#include <dc/sound/aica_comm.h>
#include <dc/spu.h>
#include <string.h>

#include "sh_log.h"

#define MAX_VOICES 24

static uint32_t s_base;
static int      s_chn[MAX_VOICES];
static int      s_voices;

/* Returns the AICA RAM offset of a `bytes` sample area, 0 on failure. */
uint32_t ShDc_AicaInit(int voices, uint32_t bytes)
{
    int i;

    if (s_base)
        return s_base;
    if (voices > MAX_VOICES)
        voices = MAX_VOICES;
    snd_init();
    /* KOS requires a balanced queue stop/start pair. */
    snd_sh4_to_aica_stop();
    snd_sh4_to_aica_start();
    s_base = snd_mem_malloc(bytes);
    if (!s_base)
    {
        SH_DBG("[AICA] snd_mem_malloc(%lu) failed: %lu bytes free", (unsigned long)bytes,
               (unsigned long)snd_mem_available());
        return 0;
    }
    spu_memset_sq(s_base, 0, bytes);
    for (i = 0; i < voices; i++)
        s_chn[i] = snd_sfx_chn_alloc();
    s_voices = voices;
    SH_DBG("[AICA] %d channels (%d..%d), sample area %lu KB at 0x%06lx, %lu KB left", voices,
           s_chn[0], s_chn[voices - 1], (unsigned long)(bytes / 1024), (unsigned long)s_base,
           (unsigned long)(snd_mem_available() / 1024));
    return s_base;
}

void ShDc_AicaUpload(uint32_t off, const void* src, uint32_t bytes)
{
    if (s_base && bytes)
        spu_memload(s_base + off, (void*)src, bytes);
}

static void Aica_Send(int v, uint32_t c, uint32_t base, uint32_t len, int loop, uint32_t ls,
                      uint32_t le, uint32_t freq, int vol, int pan)
{
    AICA_CMDSTR_CHANNEL(tmp, cmd, chan);

    if (!s_base || v < 0 || v >= s_voices || s_chn[v] < 0)
        return;
    memset(tmp, 0, sizeof(tmp));
    cmd->cmd       = AICA_CMD_CHAN;
    cmd->timestamp = 0;
    cmd->size      = AICA_CMDSTR_CHANNEL_SIZE;
    cmd->cmd_id    = (uint32_t)s_chn[v];
    chan->cmd       = c;
    chan->base      = s_base + base;
    chan->type      = AICA_SM_16BIT;
    chan->length    = len;
    chan->loop      = loop ? 1 : 0;
    chan->loopstart = ls;
    chan->loopend   = le;
    chan->freq      = freq;
    chan->vol       = (uint32_t)vol;
    chan->pan       = (uint32_t)pan;
    snd_sh4_to_aica(tmp, cmd->size);
}

void ShDc_AicaStart(int v, uint32_t off, uint32_t len, int loop, uint32_t ls, uint32_t freq,
                    int vol, int pan)
{
    Aica_Send(v, AICA_CH_CMD_START, off, len, loop, ls, len, freq, vol, pan);
}

void ShDc_AicaUpdate(int v, uint32_t freq, int vol, int pan)
{
    Aica_Send(v, AICA_CH_CMD_UPDATE | AICA_CH_UPDATE_SET_FREQ | AICA_CH_UPDATE_SET_VOL |
                 AICA_CH_UPDATE_SET_PAN, 0, 0, 0, 0, 0, freq, vol, pan);
}

void ShDc_AicaStop(int v)
{
    Aica_Send(v, AICA_CH_CMD_STOP, 0, 0, 0, 0, 0, 44100, 0, 128);
}
