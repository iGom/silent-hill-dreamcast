/*
 * fmv_dc.c - story movies (intro + cutscenes) on the Dreamcast.
 *
 * FMV_Play(file_idx, max_frames) is the game's only entry point (open_main in
 * src/screens/stream/stream.c); it blocks until the movie ends, max_frames
 * frames played (0 = all), or Start / a face button skips it, and returns
 * with the GPU in the post-VSync state the game expects, as fmv_xbox.c does.
 *
 * Data: /cd/FMV.PAK (tools/mkfmvpack.py) holds each movie as records in disc
 * order: the audio sectors that precede a frame, then that frame's MDEC
 * bitstream. Reading one file front to back keeps the drive streaming; the
 * audio goes to the XA player's ring (XaDc_Movie*), the frame through
 * mdec_dc.c into a PVR texture drawn full screen (GpuNv2a_MovieBlit).
 *
 * Pacing as fmv_xbox.c: 15 fps against the wall clock from the first shown
 * frame; a frame whose slot already passed is not decoded (STR frames are all
 * intra), at most FMV_MAX_DROPS in a row so the sound keeps being fed.
 */
#include <kos.h>
#include <stdint.h>
#include <string.h>

#include "sh_log.h"

extern unsigned long long ShDc_TimeNs(void);
extern int            VSync(int mode);
extern unsigned short Pad_DcButtons(void);
extern void           GpuXbox_ClearColorReset(void);
extern int            GpuNv2a_MovieUpload(const uint16_t* rgb565, int w, int h);
extern void           GpuNv2a_MovieBlit(void);
extern int            MdecDc_Decode565(const uint8_t* bytes, size_t n, int w, int h, uint16_t* out);
extern void           XaDc_MovieBegin(int rate, int stereo);
extern uint32_t       XaDc_MovieRoom(void);
extern void           XaDc_MovieFeed(const uint8_t* entry);
extern void           XaDc_MovieEnd(void);

#define PAK_PATH      "/cd/FMV.PAK"
#define FIRST_FILE    2044          /* FILE_XA_05_02152: FMV table index 0 */
#define MOVIES_MAX    32
#define AUDIO_ENTRY   (4 + 18 * 128)
#define BS_MAX        (64 * 1024)
#define FRAME_W_MAX   320
#define FRAME_H_MAX   256
#define READ_CHUNK    (64 * 1024)
#define FMV_MAX_DROPS 4
#define SKIP_MASK     0xF008u       /* Start, Triangle, Circle, Cross, Square */

typedef struct
{
    uint32_t off, bytes, frames;
} MovieEntry;

static file_t     s_fd = -1;
static MovieEntry s_movies[MOVIES_MAX];
static uint32_t   s_movieCount;

static uint8_t  s_chunk[READ_CHUNK] __attribute__((aligned(32)));
static uint32_t s_chunkPos, s_chunkLen;
static uint32_t s_fileNext, s_fileEnd;

static uint8_t  s_bs[BS_MAX] __attribute__((aligned(32)));
static uint8_t  s_audio[AUDIO_ENTRY] __attribute__((aligned(4)));
static uint16_t s_frame[FRAME_W_MAX * FRAME_H_MAX] __attribute__((aligned(32)));

static int Pak_Open(void)
{
    static int s_tried;
    uint32_t   hdr[3];

    if (s_fd != -1)
        return 1;
    if (s_tried)
        return 0;
    s_tried = 1;
    s_fd    = fs_open(PAK_PATH, O_RDONLY);
    if (s_fd == -1)
    {
        SH_DBG("[FMV] no %s: movies are skipped", PAK_PATH);
        return 0;
    }
    if (fs_read(s_fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || memcmp(hdr, "SHFV", 4) ||
        hdr[1] != 1 || hdr[2] > MOVIES_MAX ||
        fs_read(s_fd, s_movies, hdr[2] * sizeof(MovieEntry)) != (ssize_t)(hdr[2] * sizeof(MovieEntry)))
    {
        SH_DBG("[FMV] %s: bad header", PAK_PATH);
        fs_close(s_fd);
        s_fd = -1;
        return 0;
    }
    s_movieCount = hdr[2];
    return 1;
}

/* Sequential reader over one movie's bytes, in READ_CHUNK pieces. */
static void Rd_Begin(uint32_t off, uint32_t bytes)
{
    s_fileNext = off;
    s_fileEnd  = off + bytes;
    s_chunkPos = s_chunkLen = 0;
    fs_seek(s_fd, off, SEEK_SET);
}

static int Rd_Get(void* dst, uint32_t n)
{
    uint8_t* d = dst;
    while (n)
    {
        uint32_t k;
        if (s_chunkPos == s_chunkLen)
        {
            uint32_t want = s_fileEnd - s_fileNext;
            if (want == 0)
                return 0;
            if (want > READ_CHUNK)
                want = READ_CHUNK;
            if (fs_read(s_fd, s_chunk, want) != (ssize_t)want)
                return 0;
            s_fileNext += want;
            s_chunkPos  = 0;
            s_chunkLen  = want;
        }
        k = s_chunkLen - s_chunkPos;
        if (k > n)
            k = n;
        memcpy(d, s_chunk + s_chunkPos, k);
        s_chunkPos += k;
        d          += k;
        n          -= k;
    }
    return 1;
}

static uint32_t NowMs(void) { return (uint32_t)(ShDc_TimeNs() / 1000000ULL); }

static int Skip_Held(void) { return ((~(unsigned)Pad_DcButtons()) & SKIP_MASK) != 0; }

/* Armed only once the buttons were seen released: the press that started the
 * movie (New Game, a door) must not skip it. */
static int Skip_Poll(int* armed)
{
    int held = Skip_Held();
    if (!*armed)
    {
        if (!held)
            *armed = 1;
        return 0;
    }
    return held;
}

static uint32_t SlotEnd(uint32_t base, int frame) { return base + (uint32_t)((frame + 1) * 200 / 3); }

int FMV_Play(int file_idx, int max_frames)
{
    const MovieEntry* m;
    int      idx = file_idx - FIRST_FILE;
    int      done = 0, dropped = 0, drops = 0, fails = 0, audioOn = 0;
    int      armed = 0, skipped = 0, haveBase = 0, decodeMsMax = 0, audioStall = 0;
    uint32_t base = 0, decodeMsSum = 0, decoded = 0;

    if (!Pak_Open())
        return -1;
    if (idx < 0 || (uint32_t)idx >= s_movieCount || !s_movies[idx].frames)
    {
        SH_DBG("[FMV] file %d not in FMV.PAK", file_idx);
        return -1;
    }
    m = &s_movies[idx];
    SH_DBG("[FMV] start file %d (movie %d): %lu frames, %lu KB, maxFrames=%d", file_idx, idx,
           (unsigned long)m->frames, (unsigned long)(m->bytes / 1024), max_frames);
    GpuXbox_ClearColorReset();
    Rd_Begin(m->off, m->bytes);

    for (;;)
    {
        uint16_t rec[4];
        uint32_t bsBytes;
        int      w, h, i;

        if (!Rd_Get(rec, 8) || !Rd_Get(&bsBytes, 4))
            break;
        w = rec[0];
        h = rec[1];
        for (i = 0; i < rec[2]; i++)
        {
            if (!Rd_Get(s_audio, AUDIO_ENTRY))
                break;
            if (!audioOn)
            {
                XaDc_MovieBegin(((s_audio[3] >> 2) & 3) ? 18900 : 37800, s_audio[3] & 1);
                audioOn = 1;
            }
            {
                /* The AICA drains the ring in real time; if it ever stops, drop
                 * sound rather than wait forever with the picture frozen. */
                int waited = 0;
                while (XaDc_MovieRoom() < 4032u && waited < 300)
                {
                    thd_sleep(5);
                    waited += 5;
                }
                if (waited < 300)
                    XaDc_MovieFeed(s_audio);
                else if (!audioStall++)
                    SH_DBG("[FMV] sound ring not draining: audio sectors dropped");
            }
        }
        if (bsBytes > BS_MAX || !Rd_Get(s_bs, (bsBytes + 3u) & ~3u))
        {
            SH_DBG("[FMV] bad record at frame %d (bitstream %lu bytes)", done, (unsigned long)bsBytes);
            break;
        }
        if (w == 0)
            continue;
        if (max_frames > 0 && done >= max_frames)
            break;
        if (w > FRAME_W_MAX || h > FRAME_H_MAX)
        {
            SH_DBG("[FMV] frame %dx%d too large", w, h);
            break;
        }

        if (haveBase && drops < FMV_MAX_DROPS && (int32_t)(NowMs() - SlotEnd(base, done)) >= 0)
        {
            done++;
            dropped++;
            drops++;
            continue;
        }
        drops = 0;

        {
            uint32_t t0 = NowMs(), dt;
            if (MdecDc_Decode565(s_bs, bsBytes, w, h, s_frame) < 0)
            {
                memset(s_frame, 0, (size_t)w * h * 2);
                fails++;
            }
            dt = NowMs() - t0;
            decodeMsSum += dt;
            decoded++;
            if ((int)dt > decodeMsMax)
                decodeMsMax = (int)dt;
        }
        GpuNv2a_MovieUpload(s_frame, w, h);

        GpuNv2a_MovieBlit();
        VSync(0);
        if (!haveBase)
        {
            haveBase = 1;
            base     = NowMs();
        }
        if (Skip_Poll(&armed))
            skipped = 1;
        while (!skipped && (int32_t)(NowMs() - SlotEnd(base, done)) < 0)
        {
            GpuNv2a_MovieBlit();
            VSync(0);
            if (Skip_Poll(&armed))
                skipped = 1;
        }
        done++;
        if ((done % 150) == 0)
            SH_DBG("[FMV] frame %d: dropped %d, decode avg %lu ms max %d ms", done, dropped,
                   (unsigned long)(decodeMsSum / (decoded ? decoded : 1)), decodeMsMax);
        if (skipped)
        {
            SH_DBG("[FMV] skipped at frame %d", done);
            break;
        }
    }

    if (audioOn)
        XaDc_MovieEnd();
    {
        int v;
        for (v = 0; v < 60 && Skip_Held(); v++)
            VSync(0);
    }
    SH_DBG("[FMV] end file %d: %d frames (%d dropped, %d decode fails), decode avg %lu ms max %d ms",
           file_idx, done, dropped, fails, (unsigned long)(decodeMsSum / (decoded ? decoded : 1)),
           decodeMsMax);
    return 0;
}
