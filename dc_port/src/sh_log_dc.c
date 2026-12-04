/*
 * sh_log_dc.c - SH_DBG sink for the Dreamcast.
 *
 * SH_DBG is fprintf(g_ShDebugLog, ...). g_ShDebugLog is a funopen stream that
 * appends every line to g_ShDcLogRing; the game thread copies it to stdout
 * (KOS dbgio: the dcload console on hardware, SCIF otherwise) while it waits
 * for vblank, see ShDc_LogDrainStep.
 *
 *  - g_ShDcLogRing, a RAM ring with a fixed header, which ShDc_LogDumpVmu
 *    copies to /vmu/a1/SHDCLOG. Flycast on Windows surfaces neither SCIF nor
 *    a GDB server, but it persists the VMU image, which
 *    dc_port/tools/flycast_log.sh reads back. On hardware the same file is
 *    the log of a run with no dcload attached.
 */
#include <kos.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <fcntl.h>

#include "sh_log.h"

FILE* g_ShDebugLog          = NULL;
int   g_ShDebugEchoStdout   = 0;
int   g_XboxLogDiag         = 0;
void (*g_ShOverlayPushLine)(const char*)  = NULL;
void (*g_ShOverlayToastLine)(const char*) = NULL;

#define SH_DC_LOG_RING_SIZE (64 * 1024)

/* Layout is read by the host tool: keep magic first and the fields 32-bit. */
typedef struct {
    char              magic[8];    /* "SHDCLOG1" */
    uint32_t          size;        /* bytes in data[] */
    volatile uint32_t head;        /* total bytes ever written; data[head % size] is next */
    char              data[SH_DC_LOG_RING_SIZE];
} ShDcLogRing;

ShDcLogRing g_ShDcLogRing = { { 'S', 'H', 'D', 'C', 'L', 'O', 'G', '1' }, SH_DC_LOG_RING_SIZE, 0, { 0 } };

/* The boot sequence is the part of a log that matters most and the first to be
 * overwritten (a stuck state can flood the ring in seconds), so its first
 * bytes are kept apart. */
#define SH_DC_BOOT_LOG_SIZE (8 * 1024)
static char     s_bootLog[SH_DC_BOOT_LOG_SIZE];
static uint32_t s_bootLen;

void ShDc_LogRingWrite(const char* buf, int n)
{
    int i;
    for (i = 0; i < n && s_bootLen < SH_DC_BOOT_LOG_SIZE; i++)
        s_bootLog[s_bootLen++] = buf[i];
    for (i = 0; i < n; i++)
    {
        g_ShDcLogRing.data[g_ShDcLogRing.head % SH_DC_LOG_RING_SIZE] = buf[i];
        g_ShDcLogRing.head++;
    }
}

/* Same two gates as sh_log_xbox.c. FLOODS (per prim / per collision) need
 * log_diag=2; GATED (per glyph, per frame, per audio task) need log_diag=1.
 * Debug builds run at 1 so the frame telemetry used for measuring stays on. */
static const char* const FLOODS[] = {
    "[BIGPRIM]", "[COLL-MISS]", "[WALL-HIT]", "[WALLANIM]", "[FLEX]", "[WALLSTOP]",
    "[FONTDUMP]", "[TXTPG]", "[TXSPR]", "[SFX]", "[MUZZLE]",
};
static const char* const GATED[] = {
    "[SH_AUDIO]", "[SH_BGM]", "[UIDIAG]", "[UPD]", "[UPD2]", "[POST]",
    "[FOGST]", "[FOGPAD]", "[ABR]", "[RAIN]", "[FSQ]", "[SS]", "[FXDROP]", "[BATCH]",
    "[STORE]", "[ZETA]", "[ITEMZ]", "[OTT]", "[OTS]", "[SLOWFRAME]",
};

static int Sh_LogPrefix(const char* fmt, const char* const* list, int n)
{
    int i;
    for (i = 0; i < n; i++)
    {
        const char* g = list[i];
        const char* f = fmt;
        while (*g && *g == *f) { g++; f++; }
        if (*g == '\0')
            return 1;
    }
    return 0;
}

int Sh_LogAllow(const char* fmt)
{
    if (!fmt || fmt[0] != '[')
        return 1;
    if (g_XboxLogDiag < 2 && Sh_LogPrefix(fmt, FLOODS, (int)(sizeof(FLOODS) / sizeof(FLOODS[0]))))
        return 0;
    if (g_XboxLogDiag < 1 && Sh_LogPrefix(fmt, GATED, (int)(sizeof(GATED) / sizeof(GATED[0]))))
        return 0;
    return 1;
}

/* SH_DBG only appends to the ring. The serial port (or dcload link) is far
 * too slow to write in line: SCIF busy-waits ~87 us per byte, and a message
 * box logging per glyph cost whole frames. Instead the game thread drains the
 * ring a few bytes at a time while it waits for vblank (gpu_pvr.c), time it
 * would spend spinning anyway. (A separate low-priority thread never ran:
 * the vblank wait has to spin, sleeping in it measured ~15 ms/frame slower.)
 * If the game outruns the console by a whole ring, the gap is reported. */
static uint32_t s_drained;

int ShDc_LogDrainStep(void)
{
    uint32_t head = g_ShDcLogRing.head;
    uint32_t off, n;

    if (head - s_drained > SH_DC_LOG_RING_SIZE)
    {
        printf("\n[log: %lu bytes dropped before reaching the console]\n",
               (unsigned long)(head - s_drained - SH_DC_LOG_RING_SIZE));
        s_drained = head - SH_DC_LOG_RING_SIZE;
    }
    if (s_drained == head)
        return 0;
    off = s_drained % SH_DC_LOG_RING_SIZE;
    n   = head - s_drained;
    if (n > SH_DC_LOG_RING_SIZE - off)
        n = SH_DC_LOG_RING_SIZE - off;
    if (n > 16)
        n = 16;
    fwrite(&g_ShDcLogRing.data[off], 1, n, stdout);
    s_drained += n;
    return 1;
}

static int Dc_LogWrite(void* cookie, const char* buf, int n)
{
    (void)cookie;
    ShDc_LogRingWrite(buf, n);
    return n;
}

void SH_DebugLogInit(void)
{
#if defined(SH_DC_DEBUG)
    g_XboxLogDiag = 1;
#endif
    /* Unbuffered: the drain hands dbgio small pieces itself. */
    setvbuf(stdout, NULL, _IONBF, 0);
    g_ShDebugLog = funopen(NULL, NULL, Dc_LogWrite, NULL, NULL);
    if (g_ShDebugLog)
        setvbuf(g_ShDebugLog, NULL, _IOLBF, 0);
    else
        g_ShDebugLog = stdout;
}

/* Pushes the stream's line buffer into the ring; the vblank wait does the
 * (slow) console output. Crash reports bypass all this through dbglog. */
void SH_DebugLogFlush(void)
{
    if (g_ShDebugLog && g_ShDebugLog != stdout)
        fflush(g_ShDebugLog);
}

/* Boot head + newest tail of the ring. Bounded so it always fits a freshly
 * formatted VMU (200 free blocks = 100 KB) next to whatever else is on it. */
#define SH_DC_VMU_TAIL_MAX (40 * 1024)
static char s_vmuBuf[SH_DC_BOOT_LOG_SIZE + 64 + SH_DC_VMU_TAIL_MAX];

int ShDc_LogDumpVmu(void)
{
    static const char GAP[] = "\n[... log trimmed: boot head above, newest tail below ...]\n";
    uint32_t head = g_ShDcLogRing.head;
    uint32_t tail, i, n = 0;
    file_t   fd;
    ssize_t  w;

    if (head <= s_bootLen + SH_DC_VMU_TAIL_MAX)
    {
        tail = head > SH_DC_LOG_RING_SIZE ? SH_DC_LOG_RING_SIZE : head;
    }
    else
    {
        memcpy(s_vmuBuf, s_bootLog, s_bootLen);
        n = s_bootLen;
        memcpy(s_vmuBuf + n, GAP, sizeof(GAP) - 1);
        n += sizeof(GAP) - 1;
        tail = SH_DC_VMU_TAIL_MAX;
    }
    for (i = 0; i < tail; i++)
        s_vmuBuf[n++] = g_ShDcLogRing.data[(head - tail + i) % SH_DC_LOG_RING_SIZE];

    fd = fs_open("/vmu/a1/SHDCLOG", O_WRONLY | O_CREAT | O_TRUNC | O_META);
    if (fd == FILEHND_INVALID)
        return -1;
    w = fs_write(fd, s_vmuBuf, n);
    fs_close(fd);
    return w == (ssize_t)n ? 0 : -1;
}
