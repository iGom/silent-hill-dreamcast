/*
 * spu_dc.c - libspu on the AICA (step 6a).
 *
 * The Xbox mixer (xbox_port/src/audio_xbox.c) decodes and mixes 24 voices on
 * the CPU; the DC is already CPU-bound, so here the AICA plays them. Every
 * SpuWrite is decoded from PSX ADPCM to PCM16 as it arrives, straight into
 * AICA RAM at a fixed ratio: one 16-byte ADPCM block (28 samples) becomes 56
 * bytes, so SPU address A plays from AICA offset A / 16 * 56 and all of the
 * 512 KB SPU RAM maps onto 1.75 MB. Only the block flags stay in main RAM
 * (32 KB): key-on reads them to find the sample's end and loop point.
 *
 * Not reproduced yet: ADSR envelopes (notes start and stop at full level),
 * reverb, pitch/volume sweeps. Key status of a one-shot is timed on the SH4
 * from its length and rate, which is what the sound driver polls.
 */
#include <string.h>

#include "game.h"
#include "sh_log.h"

#include <libspu.h>

#define SPU_RAM_SIZE  0x80000
#define SPU_VOICES    24
#define BLOCKS        (SPU_RAM_SIZE / 16)
#define BLOCK_PCM     56                 /* 28 PCM16 samples */
#define AICA_BYTES    (BLOCKS * BLOCK_PCM)
#define MAX_SAMPLES   65532              /* AICA loop registers are 16-bit */

#define ADPCM_END     0x01
#define ADPCM_REPEAT  0x02
#define ADPCM_LSTART  0x04

extern unsigned int ShDc_AicaInit(int voices, unsigned int bytes);
extern void         ShDc_AicaUpload(unsigned int off, const void* src, unsigned int bytes);
extern void         ShDc_AicaStart(int v, unsigned int off, unsigned int len, int loop,
                                   unsigned int ls, unsigned int freq, int vol, int pan);
extern void         ShDc_AicaUpdate(int v, unsigned int freq, int vol, int pan);
extern void         ShDc_AicaStop(int v);
extern unsigned long long ShDc_TimeNs(void);

typedef struct
{
    unsigned int       addr, loopAddr;
    int                volL, volR;
    unsigned short     pitch;
    int                active, looping;
    unsigned long long endNs;            /* one-shot: when the AICA reaches the end */
    unsigned int       freq;
    int                vol, pan;         /* last values sent */
} Voice;

static Voice         s_v[SPU_VOICES];
static unsigned char s_flags[BLOCKS];
static unsigned int  s_xferAddr;
static unsigned int  s_nextBlock = 0xFFFFFFFFu;  /* block that continues the ADPCM history */
static int           s_hist1, s_hist2;
static int           s_masterL = 0x3FFF, s_masterR = 0x3FFF;
static int           s_ok;

static short         s_pcm[64 * 28] __attribute__((aligned(32)));

void SpuInit(void)
{
    int i;

    if (s_ok)
        return;
    memset(s_v, 0, sizeof(s_v));
    memset(s_flags, 0, sizeof(s_flags));
    for (i = 0; i < SPU_VOICES; i++)
    {
        s_v[i].volL  = s_v[i].volR = 0x3FFF;
        s_v[i].pitch = 4096;
    }
    s_ok = ShDc_AicaInit(SPU_VOICES, AICA_BYTES) != 0;
    SH_DBG("[SH_AUDIO] AICA SPU %s", s_ok ? "up" : "FAILED: silent");
}

void SpuQuit(void)                                 { }
int  SpuInitMalloc(int num, char* top)             { (void)num; (void)top; return 0; }
int  SpuSetTransferMode(int mode)                  { return mode; }
int  SpuIsTransferCompleted(int flag)              { (void)flag; return 1; }

unsigned int SpuSetTransferStartAddr(unsigned int addr)
{
    s_xferAddr = addr < SPU_RAM_SIZE ? addr : SPU_RAM_SIZE - 16;
    return addr;
}

/* PSX SPU ADPCM, integer form (psx-spx): filters 0..4 in 1/64 units. */
static const int s_k0[5] = { 0, 60, 115, 98, 122 };
static const int s_k1[5] = { 0, 0, -52, -55, -60 };

static void Spu_DecodeBlocks(const unsigned char* src, unsigned int block, int n)
{
    int    b, j;
    short* out = s_pcm;

    if (block != s_nextBlock)
        s_hist1 = s_hist2 = 0;
    for (b = 0; b < n; b++, src += 16)
    {
        const int shift = src[0] & 0x0F;
        int       filt  = (src[0] >> 4) & 0x0F;
        const int sh    = shift > 12 ? 3 : 12 - shift;   /* reserved shifts 13..15 act as 9 */
        int       k0, k1, h1 = s_hist1, h2 = s_hist2;

        if (filt > 4)
            filt = 4;
        k0 = s_k0[filt];
        k1 = s_k1[filt];
        s_flags[block + b] = src[1];
        for (j = 2; j < 16; j++)
        {
            int nib, k, s;
            for (k = 0; k < 2; k++)
            {
                nib = k ? (src[j] >> 4) : (src[j] & 0x0F);
                s   = ((short)(nib << 12) >> 12) << sh;
                s  += (h1 * k0 + h2 * k1 + 32) >> 6;
                if (s > 32767)  s = 32767;
                if (s < -32768) s = -32768;
                *out++ = (short)s;
                h2 = h1;
                h1 = s;
            }
        }
        if (src[1] & ADPCM_END)
            h1 = h2 = 0;
        s_hist1 = h1;
        s_hist2 = h2;
    }
    s_nextBlock = block + (unsigned)n;
    ShDc_AicaUpload(block * BLOCK_PCM, s_pcm, (unsigned)n * BLOCK_PCM);
}

unsigned int SpuWrite(unsigned char* addr, unsigned int size)
{
    unsigned int block = s_xferAddr >> 4, left;

    if (!addr || !size)
        return 0;
    if (s_xferAddr + size > SPU_RAM_SIZE)
        size = SPU_RAM_SIZE - s_xferAddr;
    left = size >> 4;
    while (s_ok && left)
    {
        int n = left > 64 ? 64 : (int)left;
        Spu_DecodeBlocks(addr, block, n);
        addr  += n * 16;
        block += (unsigned)n;
        left  -= (unsigned)n;
    }
    s_xferAddr += size;
    return size;
}

static int Spu_Abs(int v)
{
    if (v < 0)
        v = -v;
    return v > 0x3FFF ? 0x3FFF : v;
}

/* PSX L/R amplitudes (Q14) and master -> KOS volume 0..255 + pan 0..255. */
static void Spu_VolPan(const Voice* v, int* vol, int* pan)
{
    int l = Spu_Abs(v->volL) * s_masterL >> 14;
    int r = Spu_Abs(v->volR) * s_masterR >> 14;
    int m = l > r ? l : r;

    *vol = m * 255 / 0x3FFF;
    *pan = m ? 128 + (r - l) * 127 / m : 128;
}

static unsigned int Spu_Freq(unsigned short pitch)
{
    return (unsigned int)((44100u * (unsigned)pitch) >> 12);
}

static void Spu_Refresh(int i)
{
    Voice*       v = &s_v[i];
    int          vol, pan;
    unsigned int freq = Spu_Freq(v->pitch);

    if (!v->active)
        return;
    Spu_VolPan(v, &vol, &pan);
    if (freq == v->freq && vol == v->vol && pan == v->pan)
        return;
    if (!v->looping && freq != v->freq && v->freq && freq)
    {
        unsigned long long now = ShDc_TimeNs();
        if (v->endNs > now)
            v->endNs = now + (v->endNs - now) * v->freq / freq;
    }
    v->freq = freq;
    v->vol  = vol;
    v->pan  = pan;
    ShDc_AicaUpdate(i, freq, vol, pan);
}

void SpuSetVoiceAttr(SpuVoiceAttr* a)
{
    int i;

    if (!a)
        return;
    for (i = 0; i < SPU_VOICES; i++)
    {
        Voice* v;
        if (!(a->voice & SPU_VOICECH(i)))
            continue;
        v = &s_v[i];
        if (a->mask & SPU_VOICE_WDSA)  v->addr     = a->addr;
        if (a->mask & SPU_VOICE_LSAX)  v->loopAddr = a->loop_addr;
        if (a->mask & SPU_VOICE_VOLL)  v->volL     = a->volume.left;
        if (a->mask & SPU_VOICE_VOLR)  v->volR     = a->volume.right;
        if (a->mask & SPU_VOICE_PITCH) v->pitch    = a->pitch;
        if (a->mask & (SPU_VOICE_VOLL | SPU_VOICE_VOLR | SPU_VOICE_PITCH))
            Spu_Refresh(i);
    }
}

void SpuGetVoiceAttr(SpuVoiceAttr* a)
{
    int i;

    if (!a)
        return;
    for (i = 0; i < SPU_VOICES; i++)
    {
        const Voice* v = &s_v[i];
        if (!(a->voice & SPU_VOICECH(i)))
            continue;
        a->volume.left  = (short)v->volL;
        a->volume.right = (short)v->volR;
        a->volumex      = a->volume;
        a->pitch        = v->pitch;
        a->addr         = v->addr;
        a->loop_addr    = v->loopAddr;
        a->envx         = 0;
        return;
    }
}

static void Spu_KeyOn(int i)
{
    Voice*       v  = &s_v[i];
    unsigned int b0 = (v->addr & (SPU_RAM_SIZE - 1)) >> 4, b = b0, ls = b0;
    unsigned int len, freq;
    int          vol, pan, loop;

    for (;;)
    {
        unsigned char f = s_flags[b];
        if (f & ADPCM_LSTART)
            ls = b;
        if ((f & ADPCM_END) || (b - b0 + 1) * 28 >= MAX_SAMPLES || b + 1 >= BLOCKS)
            break;
        b++;
    }
    len  = (b - b0 + 1) * 28;
    if (len > MAX_SAMPLES)
        len = MAX_SAMPLES;
    loop = (s_flags[b] & (ADPCM_END | ADPCM_REPEAT)) == (ADPCM_END | ADPCM_REPEAT);
    freq = Spu_Freq(v->pitch);
    Spu_VolPan(v, &vol, &pan);

    v->active  = 1;
    v->looping = loop;
    v->freq    = freq;
    v->vol     = vol;
    v->pan     = pan;
    v->endNs   = ShDc_TimeNs() + (freq ? (unsigned long long)len * 1000000000ULL / freq : 0);
    ShDc_AicaStart(i, b0 * BLOCK_PCM, len, loop, (ls - b0) * 28, freq, vol, pan);
}

void SpuSetKey(int on_off, unsigned int bits)
{
    int i;

    for (i = 0; i < SPU_VOICES; i++)
    {
        if (!(bits & SPU_VOICECH(i)))
            continue;
        if (on_off == SPU_ON)
        {
            if (s_ok)
                Spu_KeyOn(i);
        }
        else if (s_v[i].active)
        {
            s_v[i].active = 0;
            ShDc_AicaStop(i);
        }
    }
}

void SpuSetKeyOnWithAttr(SpuVoiceAttr* a)
{
    if (!a)
        return;
    SpuSetVoiceAttr(a);
    SpuSetKey(SPU_ON, a->voice);
}

int SpuGetKeyStatus(unsigned int voice_bit)
{
    int i;

    for (i = 0; i < SPU_VOICES; i++)
    {
        Voice* v = &s_v[i];
        if (!(voice_bit & SPU_VOICECH(i)))
            continue;
        if (v->active && !v->looping && ShDc_TimeNs() >= v->endNs)
            v->active = 0;
        return v->active ? SPU_ON : SPU_OFF;
    }
    return SPU_OFF;
}

void SpuSetCommonAttr(SpuCommonAttr* a)
{
    int i;

    if (!a)
        return;
    if (a->mask & SPU_COMMON_MVOLL) s_masterL = Spu_Abs(a->mvol.left);
    if (a->mask & SPU_COMMON_MVOLR) s_masterR = Spu_Abs(a->mvol.right);
    for (i = 0; i < SPU_VOICES; i++)
        Spu_Refresh(i);
}

/* Quickload's SFX stop: only loops never end on their own (see audio_xbox.c). */
void Pc_SpuStopLoopingVoices(void)
{
    int i;

    for (i = 0; i < SPU_VOICES; i++)
        if (s_v[i].active && s_v[i].looping)
        {
            s_v[i].active = 0;
            ShDc_AicaStop(i);
        }
}

int          SpuSetReverb(int on_off)                     { return on_off; }
int          SpuSetReverbModeParam(SpuReverbAttr* a)      { (void)a; return 0; }
unsigned int SpuSetReverbVoice(int on_off, unsigned int v){ (void)on_off; return v; }
int          SpuReserveReverbWorkArea(int on_off)         { (void)on_off; return 1; }
int          SpuClearReverbWorkArea(int mode)             { (void)mode; return 0; }

void PsyX_SPUAL_SetNextKeyOnAzimuth(int azimuthQ12)  { (void)azimuthQ12; }
void PsyX_SPUAL_ClearNextKeyOnAzimuth(void)          { }
void PsyX_SPUAL_SetVoiceAzimuth(int voice, int azQ12){ (void)voice; (void)azQ12; }
