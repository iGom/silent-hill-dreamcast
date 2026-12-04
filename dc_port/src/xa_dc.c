/*
 * xa_dc.c - CD-XA voice/music lines on the Dreamcast (step 6b).
 *
 * Same game-facing surface and pacing as xbox_port/src/xa_xbox.c (the
 * XaPlayer_* calls from sd_call.c / MainLoop, Xa_SignalPlaybackFinished on
 * every finish, the authored end-of-line pad and the modelled seek delay), but
 * the sectors come from /cd/XA.PAK (tools/mkxapack.py), where every channel's
 * sectors are stored back to back, and the PCM goes to the AICA through a KOS
 * snd_stream at the line's own rate (37800/18900 Hz): the AICA resamples, the
 * SH4 only decodes ADPCM.
 *
 * Disc reads and decoding run on the "sh-xa" thread, which also polls the
 * stream, so a slow GD-ROM seek never stalls a game frame. The game thread
 * only starts/stops lines and checks for the end.
 */
#include <kos.h>
#include <dc/sound/sound.h>
#include <dc/sound/stream.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "sh_log.h"

extern void               Xa_SignalPlaybackFinished(void);
extern uint32_t           Pc_XaSeek_LineDelayMs(void);
extern unsigned long long ShDc_TimeNs(void);
extern unsigned int       g_FileXaLoc[];

typedef struct
{
    uint8_t  xaFileIdx_0;
    uint8_t  pad_1[3];
    uint32_t sector_4_bits : 24;
    uint8_t  field_4_24;
    uint32_t audioLength_8_bits : 24;
    uint8_t  field_8_24;
} s_XaItemData;
extern s_XaItemData g_XaItemData[727];

/* ------------------------------------------------------------- pack */

typedef struct
{
    char     magic[4];
    uint32_t version, xaStartLba, xaSectors, streams, tableOff, lookupOff, dataOff;
} PakHeader;

typedef struct
{
    uint32_t firstLba, count, listOff, dataOff;
    uint8_t  file, channel, pad[2];
} PakStream;

#define ENTRY_BYTES (4 + 18 * 128)
#define READ_ENTRIES 8

static file_t     s_fd = -1;
static PakHeader  s_hdr;
static PakStream* s_streams;
static uint8_t    s_bounce[READ_ENTRIES * ENTRY_BYTES + 4096] __attribute__((aligned(32)));

/* KOS's iso9660 only DMAs whole sectors from 2048-aligned positions, so read
 * the covering aligned span and copy out. */
static int Pak_Read(uint32_t off, void* dst, uint32_t bytes)
{
    while (bytes)
    {
        uint32_t a    = off & ~2047u;
        uint32_t skip = off - a;
        uint32_t n    = bytes;
        uint32_t span;

        if (skip + n > sizeof(s_bounce))
            n = (uint32_t)sizeof(s_bounce) - skip - 2048;
        span = (skip + n + 2047) & ~2047u;
        if (fs_seek(s_fd, a, SEEK_SET) != (off_t)a || fs_read(s_fd, s_bounce, span) < (ssize_t)(skip + n))
            return 0;
        memcpy(dst, s_bounce + skip, n);
        dst = (uint8_t*)dst + n;
        off += n;
        bytes -= n;
    }
    return 1;
}

static int Pak_Open(void)
{
    if (s_fd >= 0)
        return 1;
    s_fd = fs_open("/cd/XA.PAK", O_RDONLY);
    if (s_fd < 0)
    {
        SH_DBG("[XA] /cd/XA.PAK missing: voice lines stay silent");
        return 0;
    }
    if (!Pak_Read(0, &s_hdr, sizeof(s_hdr)) || memcmp(s_hdr.magic, "SHXA", 4) || s_hdr.version != 1)
    {
        SH_DBG("[XA] XA.PAK: bad header");
        fs_close(s_fd);
        s_fd = -1;
        return 0;
    }
    s_streams = malloc(s_hdr.streams * sizeof(PakStream));
    if (!s_streams || !Pak_Read(s_hdr.tableOff, s_streams, s_hdr.streams * sizeof(PakStream)))
    {
        SH_DBG("[XA] XA.PAK: stream table unreadable");
        fs_close(s_fd);
        s_fd = -1;
        return 0;
    }
    SH_DBG("[XA] XA.PAK: %lu streams, LBA %lu+%lu", (unsigned long)s_hdr.streams,
           (unsigned long)s_hdr.xaStartLba, (unsigned long)s_hdr.xaSectors);
    return 1;
}

/* --------------------------------------------------------- decode */

static const int s_fpos[8] = { 0, 60, 115, 98, 122, 0, 0, 0 };
static const int s_fneg[8] = { 0, 0, -52, -55, -60, 0, 0, 0 };

static int16_t Clamp16(int v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

/* One 28-sample sub-block; `step` interleaves stereo output. */
static void Xa_DecodeSub(const uint8_t* group, int sb, int32_t prev[2], int16_t* out, int step)
{
    const int shift = group[4 + sb] & 0xF;
    const int f     = (group[4 + sb] >> 4) & 7;
    const int fp = s_fpos[f], fn = s_fneg[f];
    const int byteIdx = sb >> 1, nibShift = (sb & 1) ? 4 : 0;
    int32_t   p0 = prev[0], p1 = prev[1];
    int       w;

    for (w = 0; w < 28; w++)
    {
        int     nib = (group[16 + w * 4 + byteIdx] >> nibShift) & 0xF;
        int32_t s   = ((int16_t)(nib << 12)) >> shift;
        s += (p0 * fp + p1 * fn + 32) >> 6;
        p1 = p0;
        p0 = s;
        *out = Clamp16(s);
        out += step;
    }
    prev[0] = p0;
    prev[1] = p1;
}

/* entry: file, channel, submode, coding, then 18 sound groups. Returns frames. */
static int Xa_DecodeEntry(const uint8_t* e, int32_t hist[2][2], int16_t* out)
{
    const int stereo = e[3] & 1;
    int       g, frames = 0;

    if ((e[3] >> 4) & 1)
        return 0;                       /* 8-bit XA: unused by SH */
    for (g = 0; g < 18; g++)
    {
        const uint8_t* grp = e + 4 + g * 128;
        int            p, sb;
        if (stereo)
            for (p = 0; p < 4; p++)
            {
                Xa_DecodeSub(grp, 2 * p, hist[0], out + frames * 2, 2);
                Xa_DecodeSub(grp, 2 * p + 1, hist[1], out + frames * 2 + 1, 2);
                frames += 28;
            }
        else
            for (sb = 0; sb < 8; sb++)
            {
                Xa_DecodeSub(grp, sb, hist[0], out + frames, 1);
                frames += 28;
            }
    }
    return frames;
}

/* ----------------------------------------------------------- state */

#define RING_SAMPLES 65536u                   /* int16, power of two */
#define RING_MASK    (RING_SAMPLES - 1u)
#define AHEAD_MS     400u
#define STREAM_BYTES 8192

static int16_t  s_ring[RING_SAMPLES];
static volatile uint32_t s_ringW, s_ringR;   /* monotonic int16 counters */
static int16_t  s_out[STREAM_BYTES] __attribute__((aligned(32)));
static int16_t  s_decoded[4032];
static uint8_t  s_entries[READ_ENTRIES * ENTRY_BYTES];

static mutex_t  s_lock = MUTEX_INITIALIZER;
static kthread_t* s_thread;
static snd_stream_hnd_t s_hnd = SND_STREAM_INVALID;

typedef struct
{
    int      playing;
    uint16_t xaIdx;
    uint32_t* list;             /* the stream's disc LBAs */
    uint32_t listCount, listCap;
    int      stream;            /* PakStream index */
    uint32_t next;              /* next entry index to decode */
    uint32_t remaining;         /* sectors still wanted */
    int      rate, stereo;
    int32_t  hist[2][2];
    int      volL, volR;        /* 0..127 */
    int      restart;           /* the thread must (re)start the AICA stream */
    int      stopStream;
} XaState;

static XaState  s_xa;
static uint32_t s_playStartMs, s_padEndMs, s_seekEndMs;

static uint32_t NowMs(void) { return (uint32_t)(ShDc_TimeNs() / 1000000ULL); }

static void* Xa_StreamCb(snd_stream_hnd_t hnd, int req, int* got)
{
    uint32_t want = (uint32_t)req / 2u, have, i;

    (void)hnd;
    if (want > STREAM_BYTES)
        want = STREAM_BYTES;
    have = s_ringW - s_ringR;
    if (s_seekEndMs)
        have = 0;                       /* modelled seek: silence until it "lands" */
    if (have > want)
        have = want;
    for (i = 0; i < have; i++)
        s_out[i] = s_ring[(s_ringR + i) & RING_MASK];
    s_ringR += have;
    if (have < want)
        memset(s_out + have, 0, (want - have) * 2u);
    *got = (int)(want * 2u);
    return s_out;
}

/* Decode until AHEAD_MS of PCM is queued. Called with s_lock held. */
static void Xa_Pump(void)
{
    const uint32_t ch     = s_xa.stereo ? 2u : 1u;
    const uint32_t target = (uint32_t)s_xa.rate * ch * AHEAD_MS / 1000u;

    while (s_xa.playing && s_xa.remaining && s_ringW - s_ringR < target)
    {
        const PakStream* st = &s_streams[s_xa.stream];
        uint32_t         n  = s_xa.listCount - s_xa.next, k;

        if (n == 0)
        {
            s_xa.remaining = 0;
            break;
        }
        if (n > READ_ENTRIES)
            n = READ_ENTRIES;
        if (n > s_xa.remaining)
            n = s_xa.remaining;
        if (!Pak_Read(st->dataOff + s_xa.next * ENTRY_BYTES, s_entries, n * ENTRY_BYTES))
        {
            SH_DBG("[XA] read failed: xaIdx=%u entry=%lu", s_xa.xaIdx, (unsigned long)s_xa.next);
            s_xa.remaining = 0;
            break;
        }
        for (k = 0; k < n; k++)
        {
            int f = Xa_DecodeEntry(s_entries + k * ENTRY_BYTES, s_xa.hist, s_decoded);
            int i, cnt = f * (int)ch;
            /* A gap of more than 32 disc sectors ends the channel, like the
             * PSX scan cap in xa_xbox.c. */
            if (s_xa.next + k + 1 < s_xa.listCount &&
                s_xa.list[s_xa.next + k + 1] - s_xa.list[s_xa.next + k] > 32)
                s_xa.remaining = k + 1;
            for (i = 0; i < cnt; i++)
                s_ring[(s_ringW + (uint32_t)i) & RING_MASK] = s_decoded[i];
            s_ringW += (uint32_t)cnt;
        }
        s_xa.next      += n;
        s_xa.remaining -= n < s_xa.remaining ? n : s_xa.remaining;
    }
}

/* snd_stream_fill asserts a channel count, which only snd_stream_start sets:
 * a stream that never started must not be polled. */
static int s_running;

static void* Xa_Thread(void* arg)
{
    (void)arg;
    for (;;)
    {
        mutex_lock(&s_lock);
        if (s_xa.stopStream && s_running)
        {
            snd_stream_stop(s_hnd);
            s_running = 0;
        }
        s_xa.stopStream = 0;
        if (s_xa.restart)
        {
            if (s_running)
                snd_stream_stop(s_hnd);
            Xa_Pump();
            snd_stream_start(s_hnd, (uint32_t)s_xa.rate, s_xa.stereo);
            s_running    = 1;
            s_xa.restart = 0;
        }
        Xa_Pump();
        if (s_running)
        {
            int v = (s_xa.volL > s_xa.volR ? s_xa.volL : s_xa.volR) * 2;
            snd_stream_volume(s_hnd, v > 255 ? 255 : v);
        }
        mutex_unlock(&s_lock);
        if (s_running)
            snd_stream_poll(s_hnd);
        thd_sleep(10);
    }
    return NULL;
}

static int Xa_Init(void)
{
    static int s_tried;
    kthread_attr_t attr;

    if (s_thread)
        return 1;
    if (s_tried)
        return 0;
    s_tried = 1;
    if (!Pak_Open())
        return 0;
    snd_stream_init_ex(2, STREAM_BYTES);
    s_hnd = snd_stream_alloc(Xa_StreamCb, STREAM_BYTES);
    if (s_hnd == SND_STREAM_INVALID)
    {
        SH_DBG("[XA] snd_stream_alloc failed (%lu bytes AICA RAM free)",
               (unsigned long)snd_mem_available());
        return 0;
    }
    memset(&attr, 0, sizeof(attr));
    attr.create_detached = true;
    attr.prio            = PRIO_DEFAULT - 1;
    attr.label           = "sh-xa";
    s_thread = thd_create_ex(&attr, Xa_Thread, NULL);
    SH_DBG("[XA] stream up (handle %d), thread %s", s_hnd, s_thread ? "running" : "FAILED");
    return s_thread != NULL;
}

/* -------------------------------------------------------- game API */

static uint32_t SectorsFromDuration(uint32_t vsyncFrames)
{
    return (630u * vsyncFrames + 2015u) / 2016u;
}

/* Stream id of the disc sector `lba`, or -1. */
static int Xa_StreamOf(uint32_t lba)
{
    uint16_t id;

    if (lba < s_hdr.xaStartLba || lba >= s_hdr.xaStartLba + s_hdr.xaSectors)
        return -1;
    if (!Pak_Read(s_hdr.lookupOff + (lba - s_hdr.xaStartLba) * 2u, &id, 2))
        return -1;
    return id == 0xFFFF ? -1 : id;
}

static int Xa_LoadList(int sid)
{
    const PakStream* st = &s_streams[sid];

    if (s_xa.stream == sid && s_xa.list)
        return 1;
    if (st->count > s_xa.listCap)
    {
        free(s_xa.list);
        s_xa.list    = malloc(st->count * 4u);
        s_xa.listCap = s_xa.list ? st->count : 0;
        if (!s_xa.list)
            return 0;
    }
    if (!Pak_Read(st->listOff, s_xa.list, st->count * 4u))
        return 0;
    s_xa.listCount = st->count;
    s_xa.stream    = sid;
    return 1;
}

static void Xa_Reject(const char* why, uint16_t xaIdx)
{
    SH_DBG("[XA] Play REJECTED: xaIdx=%u (%s)", (unsigned)xaIdx, why);
    Xa_SignalPlaybackFinished();
}

void XaPlayer_Stop(void);

void XaPlayer_Play(uint16_t xaIdx)
{
    const s_XaItemData* item;
    uint32_t            start, lo, hi;
    int                 sid, i;

    if (xaIdx >= 727)
        return Xa_Reject("index", xaIdx);
    item = &g_XaItemData[xaIdx];
    if (item->xaFileIdx_0 < 1 || item->xaFileIdx_0 > 9 || !g_FileXaLoc[item->xaFileIdx_0])
        return Xa_Reject("file", xaIdx);
    if (!Xa_Init())
        return Xa_Reject("no XA.PAK", xaIdx);
    if (s_xa.playing)
        XaPlayer_Stop();

    mutex_lock(&s_lock);
    start = g_FileXaLoc[item->xaFileIdx_0] + item->sector_4_bits;
    sid   = -1;
    for (i = 0; i < 32 && sid < 0; i++)
        sid = Xa_StreamOf(start + (uint32_t)i);
    if (sid < 0 || !Xa_LoadList(sid))
    {
        mutex_unlock(&s_lock);
        return Xa_Reject("no stream at sector", xaIdx);
    }
    lo = 0;
    hi = s_xa.listCount;
    while (lo < hi)
    {
        uint32_t mid = (lo + hi) / 2;
        if (s_xa.list[mid] < start)
            lo = mid + 1;
        else
            hi = mid;
    }
    {
        uint8_t e[4];
        if (!Pak_Read(s_streams[sid].dataOff + lo * ENTRY_BYTES, e, 4))
            e[3] = 0;
        s_xa.stereo = e[3] & 1;
        s_xa.rate   = ((e[3] >> 2) & 3) ? 18900 : 37800;
    }
    memset(s_xa.hist, 0, sizeof(s_xa.hist));
    s_xa.xaIdx     = xaIdx;
    s_xa.next      = lo;
    s_xa.remaining = SectorsFromDuration(item->audioLength_8_bits);
    s_xa.volL      = s_xa.volR = 127;   /* see xa_xbox.c: the mute-before-seek is never undone */
    s_ringR        = s_ringW;
    s_xa.playing   = 1;
    s_xa.restart   = 1;

    s_playStartMs = NowMs();
    s_padEndMs    = s_playStartMs + ((item->audioLength_8_bits + 32u) * 1000u) / 60u;
    s_seekEndMs   = Pc_XaSeek_LineDelayMs();
    if (s_seekEndMs)
        s_seekEndMs += s_playStartMs;
    mutex_unlock(&s_lock);

    SH_DBG("[XA] Play xaIdx=%u stream=%d (file %u ch %u) entry=%lu sectors=%lu %s %dHz",
           (unsigned)xaIdx, sid, s_streams[sid].file, s_streams[sid].channel, (unsigned long)lo,
           (unsigned long)s_xa.remaining, s_xa.stereo ? "stereo" : "mono", s_xa.rate);
}

void XaPlayer_PlayWithParams(uint16_t xaIdx, uint16_t fileIdx, uint32_t sectorOffset, uint32_t numSectors)
{
    (void)fileIdx; (void)sectorOffset; (void)numSectors;
    XaPlayer_Play(xaIdx);
}

void XaPlayer_Stop(void)
{
    mutex_lock(&s_lock);
    if (s_xa.playing)
    {
        s_xa.playing    = 0;
        s_xa.remaining  = 0;
        s_xa.stopStream = 1;
        s_ringR         = s_ringW;
    }
    s_seekEndMs = 0;
    mutex_unlock(&s_lock);
    Xa_SignalPlaybackFinished();
}

void XaPlayer_Update(void)
{
    uint32_t now;

    if (!s_xa.playing)
        return;
    now = NowMs();
    if (s_seekEndMs)
    {
        if ((int32_t)(now - s_seekEndMs) < 0)
            return;
        s_padEndMs    += now - s_playStartMs;
        s_playStartMs  = now;
        s_seekEndMs    = 0;
    }
    if (s_xa.remaining || s_ringR != s_ringW || (int32_t)(now - s_padEndMs) < 0)
        return;
    mutex_lock(&s_lock);
    s_xa.playing    = 0;
    s_xa.stopStream = 1;
    mutex_unlock(&s_lock);
    Xa_SignalPlaybackFinished();
}

int Xa_IsVoiceAudioDraining(void)
{
    return s_xa.playing && (s_seekEndMs || s_xa.remaining || s_ringR != s_ringW);
}

void XaPlayer_SetVolume(int16_t volLeft, int16_t volRight)
{
    s_xa.volL = volLeft < 0 ? 0 : volLeft > 127 ? 127 : volLeft;
    s_xa.volR = volRight < 0 ? 0 : volRight > 127 ? 127 : volRight;
}

int  XaPlayer_PlayFile(const char* path) { (void)path; return 0; }
void XaPlayer_StopFile(void)             { }

/* ------------------------------------------------- movie sound (fmv_dc.c) */
/* The movie player reads its audio sectors from FMV.PAK along with the frames
 * (one file read front to back) and pushes them here; the XA line player is
 * idle meanwhile, so the ring and the AICA stream are free. */
void XaDc_MovieBegin(int rate, int stereo)
{
    if (!Xa_Init())
        return;
    if (s_xa.playing)
        XaPlayer_Stop();
    mutex_lock(&s_lock);
    memset(s_xa.hist, 0, sizeof(s_xa.hist));
    s_xa.rate    = rate;
    s_xa.stereo  = stereo;
    s_xa.volL    = s_xa.volR = 127;
    s_seekEndMs  = 0;
    s_ringR      = s_ringW;
    s_xa.restart = 1;
    mutex_unlock(&s_lock);
}

/* int16 samples the ring can still take. */
uint32_t XaDc_MovieRoom(void)
{
    return RING_SAMPLES - 4096u - (s_ringW - s_ringR);
}

void XaDc_MovieFeed(const uint8_t* entry)
{
    int i, cnt;

    if (!s_thread)
        return;
    mutex_lock(&s_lock);
    cnt = Xa_DecodeEntry(entry, s_xa.hist, s_decoded) * (s_xa.stereo ? 2 : 1);
    for (i = 0; i < cnt; i++)
        s_ring[(s_ringW + (uint32_t)i) & RING_MASK] = s_decoded[i];
    s_ringW += (uint32_t)cnt;
    mutex_unlock(&s_lock);
}

void XaDc_MovieEnd(void)
{
    mutex_lock(&s_lock);
    s_xa.stopStream = 1;
    s_ringR         = s_ringW;
    mutex_unlock(&s_lock);
}

/* main_dc.c: open the pack and the AICA stream at boot, not on the first line. */
int ShDc_XaInit(void) { return Xa_Init(); }
