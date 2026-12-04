/*
 * main_dc.c - Dreamcast entry point for the Silent Hill port.
 *
 * Mirror of xbox_port/src/main_xbox.c and n64_port/src/main_n64.c: bring up
 * the HAL, initialise the PSX-RAM-emulated runtime data the way the PC port
 * does, hand control to the shared MainLoop().
 *
 * game.h is deliberately NOT included: this TU sees KOS, whose headers collide
 * by name with psyq's, so game entry points are declared extern here.
 */
#include <kos.h>
#include <malloc.h>
#include <dc/perfctr.h>
#include <stdint.h>
#include <string.h>

#include "sh_log.h"
#include "psx_memory.h"

KOS_INIT_FLAGS(INIT_DEFAULT);

/* --------------------------------------------------------------- game */

extern void MainLoop(void);
extern void Fs_QueueInitialize(void);
extern void ResetGraph(int mode);
extern void SetGraphDebug(int level);
extern void SpuInit(void);
extern void PcPort_InitCharaAnimInfo(void);
extern void PcPort_InitSdBuffers(void);
extern void AsRodata_Reformat(void);
extern void Fs_InitFileTableForRegion(int region);
extern void XboxConfig_ApplyOverrides(void);
extern void Mcard_XboxInit(void);
extern void McardDc_Load(void);
extern void McardDc_Poll(void);
extern void Gte_SelfTest(void);
extern void ShDc_GteInlineTest(void);
extern int  Cd_DcInit(void);

extern void* g_OvlDynamic;
extern void* g_OvlBodyprog;
extern void* g_Demo_PlayFileBufferPtr;
extern void* D_800ED230[2];

extern void GroanerAnimInfos_Init(void);
extern void BloodsuckerAnimInfos_Init(void);
extern void BloodyLisaAnimInfos_Init(void);
extern void AlessaAnimInfos_Init(void);
extern void GhostChildAlessaAnimInfos_Init(void);
extern void LisaAnimInfos_Init(void);
extern void KaufmannAnimInfos_Init(void);
extern void DahliaAnimInfos_Init(void);
extern void CatAnimInfos_Init(void);
extern void PuppetNurseData_Init(void);
extern void LarvalStalkerAnimInfos_Init(void);
extern void HangedScratcherAnimInfos_Init(void);
extern void CreeperAnimInfos_Init(void);
extern void SplitHeadAnimInfos_Init(void);
extern void RomperAnimInfos_Init(void);
extern void LockerDeadBodyAnimInfos_Init(void);
extern void TwinfeelerAnimInfos_Init(void);
extern void FloatstingerAnimInfos_Init(void);
extern void MonsterCybilAnimInfos_Init(void);
extern void FlaurosAnimInfos_Init(void);
extern void ParasiteAnimInfos_Init(void);
extern void GhostDoctorAnimInfos_Init(void);
extern void BloodyIncubatorAnimInfos_Init(void);
extern void IncubatorAnimInfos_Init(void);
extern void LittleIncubusAnimInfos_Init(void);
extern void IncubusAnimInfos_Init(void);
extern void Unkkown23AnimInfos_Init(void);
extern void Map6S04ExtraAnimInfos_Init(void);

/* ---------------------------------------------------------------- hal */

extern void Crash_DcInstall(void);
extern void Prof_DcStart(void);
extern void GpuNv2a_Init(void);
extern void GpuNv2a_FrameBegin(void);
extern void SH_DebugLogFlush(void);

/* ------------------------------------------------------------- clocks */

unsigned long long ShDc_TimeNs(void)
{
    return timer_ns_gettime64();
}

/* The Xbox profiling/budget code divides by 733000 per ms. Returning wall-clock
 * time in 733 MHz units keeps those budgets in real milliseconds on a 200 MHz
 * CPU; it is NOT a cycle count of the SH4.
 *
 * gpu_xbox.c calls this several times per primitive, so it must be cheap:
 * timer_ns_gettime64 plus a 64-bit divide was ~7% of an in-game frame. PRFC0
 * runs in elapsed-time mode at 200 MHz by default (KOS perfctr), and
 * x * 733/200 = x * 3.665 ~= (x * 15012) >> 12, a multiply and a shift.
 * Falls back to the TMU2 clock if something reconfigured PRFC0. */
static int s_prfcOk;

/* PRFC0 is supposed to be running by default; make sure, and make sure it
 * actually counts (an emulator may not model the performance counters). */
static void Dc_ClockInit(void)
{
    uint64_t a, b;

    if (!perf_cntr_timer_enabled())
        perf_cntr_timer_enable();
    a = perf_cntr_count(PRFC0);
    thd_sleep(2);
    b = perf_cntr_count(PRFC0);
    s_prfcOk = perf_cntr_timer_enabled() && b > a;
    SH_DBG("[CLOCK] profiling clock: %s", s_prfcOk ? "PRFC0 (200 MHz perf counter)"
                                                  : "TMU2 fallback (no perf counter)");
}

unsigned long long ShDc_CycleCounter(void)
{
    if (s_prfcOk)
        return (perf_cntr_count(PRFC0) * 15012ULL) >> 12;
    /* ns * 733/1000 ~= ns * 3002 >> 12: no 64-bit divide. */
    return (timer_ns_gettime64() * 3002ULL) >> 12;
}

/* --------------------------------------------------------- memory map */

extern char end[];

static void Dc_MemReport(const char* tag)
{
    struct mallinfo mi  = mallinfo();
    uintptr_t       brk = (uintptr_t)sbrk(0);
    uintptr_t       top = 0x8D000000u - THD_KERNEL_STACK_SIZE;

    SH_DBG("[MEM] %s: image end=%08lx brk=%08lx arena=%d KB used=%d KB free-in-arena=%d KB "
           "unclaimed=%lu KB => heap available %lu KB",
           tag, (unsigned long)(uintptr_t)end, (unsigned long)brk,
           mi.arena / 1024, mi.uordblks / 1024, mi.fordblks / 1024,
           (unsigned long)((top - brk) / 1024),
           (unsigned long)((top - brk + (uintptr_t)mi.fordblks) / 1024));
}

/* --------------------------------------------------------- game stack */

/* MainLoop runs on its own thread: KOS starts main() on the 64 KB kernel stack,
 * and the decomp's deepest paths (GTE scratch structs, ~3 KB s_GteScratchData
 * copies, recursive scene-graph walks) are sized for the PSX's flat RAM, not a
 * small thread stack. The region is painted so the high-water mark can be
 * reported instead of guessed. */
#define SH_GAME_STACK_SIZE (256 * 1024)
#define SH_STACK_PAINT     0xA5A5A5A5u

static uint32_t* s_gameStack;

static size_t Dc_StackHighWater(void)
{
    size_t i, n = SH_GAME_STACK_SIZE / 4;

    for (i = 0; i < n && s_gameStack[i] == SH_STACK_PAINT; i++)
        ;
    return (n - i) * 4;
}

extern int ShDc_LogDumpVmu(void);
typedef struct { char magic[8]; uint32_t size; volatile uint32_t head; } ShDcLogRingHdr;
extern ShDcLogRingHdr g_ShDcLogRing;

/* Debug builds also copy the log to the VMU, every SH_DC_VMU_LOG_PERIOD
 * seconds when there is anything new (first copy one period after boot, so it
 * never competes with the boot sequence). Release builds never touch the VMU
 * for logging; a crash still saves it in debug builds (crash_dc.c). */
#ifndef SH_DC_VMU_LOG_PERIOD
#define SH_DC_VMU_LOG_PERIOD 30
#endif
#if defined(SH_DC_DEBUG)
/* Debug hang watchdog: when the game thread stops presenting frames, report
 * where it is (its saved context) straight to the console, since the log ring
 * only drains during the vblank wait the hung thread never reaches. */
extern int       g_Nv2aFrameCount;
static kthread_t* s_gameThd;
extern char      _etext;
/* On a real console there is no serial console and the VMU log cannot be read
 * on a PC: write the report and the newest log lines straight onto the frame
 * being displayed (the hung game thread no longer presents), for a photo. */
#include <dc/minifont.h>
static void Dc_HangScreen(const char* head, const char* head2)
{
    enum { COLS = 640 / 8, ROWS = 480 / 16 };
    const char* data = (const char*)(&g_ShDcLogRing + 1);   /* sh_log_dc.c: data follows the header */
    uint32_t    size = g_ShDcLogRing.size;
    char        lines[ROWS][COLS + 1];
    uint16_t*   fb;
    uint32_t    end = g_ShDcLogRing.head, pos;
    int         n = 0, i, k;
    fb = (uint16_t*)(PVR_RAM_BASE + (((uint32_t)pvr_get_front_buffer() - PVR_RAM_BASE) >> 1));
    if (vid_mode->pm != PM_RGB565 || vid_mode->width != 640)
        return;
    /* Newest complete lines, walking back from the ring head. */
    pos = end;
    while (n < ROWS - 3 && pos > 0 && end - pos < size - 256)
    {
        uint32_t stop = pos, start;
        if (data[(stop - 1) % size] == '\n')
            stop--;
        start = stop;
        while (start > 0 && end - start < size - 256 &&
               data[(start - 1) % size] != '\n')
            start--;
        for (k = 0; k < COLS && start + (uint32_t)k < stop; k++)
        {
            char ch = data[(start + (uint32_t)k) % size];
            lines[n][k] = (ch >= 32 && ch < 127) ? ch : ' ';
        }
        lines[n][k] = '\0';
        n++;
        pos = start;
    }
    for (i = 0; i < 640 * 480; i++)
        fb[i] = 0;
    minifont_draw_str(fb, 640, head);
    minifont_draw_str(fb + 16 * 640, 640, head2);
    for (i = 0; i < n; i++)
        minifont_draw_str(fb + (ROWS - 1 - i) * 16 * 640, 640, lines[i]);
    {
        extern void GpuNv2a_HangOverlay(const char* const* lines, int n);
        const char* all[ROWS];
        int         m = 0;
        all[m++] = head;
        all[m++] = head2;
        for (i = n - 1; i >= 0 && m < ROWS; i--)
            all[m++] = lines[i];
        GpuNv2a_HangOverlay(all, m);
    }
}

/* Debug heartbeat on the VMU screen (independent of the video output): every
 * 2 s, the presented-frame count, the vblank count and the newest log line,
 * in a 3x5 font, 12 columns x 5 rows. On a console that shows a black screen
 * it tells a live game (counters moving) from a hung one, without a PC. */
#include <dc/maple/vmu.h>
static const uint8_t DC_FONT35[][5] = {
    /* 0-9 */
    {7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,3,1,7},{5,5,7,1,1},
    {7,4,7,1,7},{7,4,7,5,7},{7,1,1,2,2},{7,5,7,5,7},{7,5,7,1,7},
    /* A-Z */
    {2,5,7,5,5},{6,5,6,5,6},{3,4,4,4,3},{6,5,5,5,6},{7,4,6,4,7},{7,4,6,4,4},
    {3,4,5,5,3},{5,5,7,5,5},{7,2,2,2,7},{1,1,1,5,2},{5,5,6,5,5},{4,4,4,4,7},
    {5,7,7,5,5},{6,5,5,5,5},{2,5,5,5,2},{6,5,6,4,4},{2,5,5,6,3},{6,5,6,5,5},
    {3,4,2,1,6},{7,2,2,2,2},{5,5,5,5,7},{5,5,5,5,2},{5,5,7,7,5},{5,5,2,5,5},
    {5,5,2,2,2},{7,1,2,4,7},
    /* [ ] : = . - _ / ? */
    {6,4,4,4,6},{3,1,1,1,3},{0,2,0,2,0},{0,7,0,7,0},{0,0,0,0,2},{0,0,7,0,0},
    {0,0,0,0,7},{1,1,2,4,4},{6,1,2,0,2},
};

static int Dc_FontIdx(char c)
{
    static const char SYM[] = "[]:=.-_/";
    const char*       p;
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z')
        return 10 + c - 'A';
    if (c == ' ')
        return -1;
    for (p = SYM; *p; p++)
        if (*p == c)
            return 36 + (int)(p - SYM);
    return 44;
}

static void Dc_VmuStatus(void)
{
    extern unsigned GpuNv2a_VblCounter(void);
    static uint8_t  bmp[192] __attribute__((aligned(4)));
    char            rows[5][13];
    const char*     data = (const char*)(&g_ShDcLogRing + 1);
    uint32_t        size = g_ShDcLogRing.size, end = g_ShDcLogRing.head, stop, start;
    maple_device_t* dev;
    int             r, c, y, i, k;

    extern volatile uint32_t g_DcAlignFixes;
    extern uint32_t          g_DcAlignSites[32];
    extern volatile int      g_DcAlignSiteCount;
    static int               s_page;

    snprintf(rows[0], sizeof(rows[0]), "FR %d", g_Nv2aFrameCount);
    if (g_DcAlignSiteCount > 0)
    {
        /* Misaligned accesses emulated (crash_dc.c): the total, then the
         * sites three at a time, one page per update. */
        int pages = (g_DcAlignSiteCount + 2) / 3, base;
        s_page    = (s_page + 1) % pages;
        base      = s_page * 3;
        snprintf(rows[1], sizeof(rows[1]), "AL %lu", (unsigned long)g_DcAlignFixes);
        snprintf(rows[2], sizeof(rows[2]), "P%d/%d %d", s_page + 1, pages, g_DcAlignSiteCount);
        for (r = 0; r < 2; r++)
        {
            if (base + r < g_DcAlignSiteCount)
                snprintf(rows[3 + r], sizeof(rows[3 + r]), "%08lx", (unsigned long)g_DcAlignSites[base + r]);
            else
                rows[3 + r][0] = '\0';
        }
        goto draw;
    }
    snprintf(rows[1], sizeof(rows[1]), "VB %u", GpuNv2a_VblCounter());
    /* Newest log line, 36 characters over the last three rows. */
    stop = end;
    if (stop > 0 && data[(stop - 1) % size] == '\n')
        stop--;
    start = stop;
    while (start > 0 && stop - start < 200 && data[(start - 1) % size] != '\n')
        start--;
    for (r = 2, k = 0; r < 5; r++)
    {
        for (c = 0; c < 12; c++, k++)
            rows[r][c] = (start + (uint32_t)k < stop) ? data[(start + (uint32_t)k) % size] : ' ';
        rows[r][12] = '\0';
    }
draw:
    memset(bmp, 0, sizeof(bmp));
    for (r = 0; r < 5; r++)
        for (c = 0; c < 12 && rows[r][c]; c++)
        {
            int g = Dc_FontIdx(rows[r][c]);
            if (g < 0)
                continue;
            for (y = 0; y < 5; y++)
                for (i = 0; i < 3; i++)
                    if (DC_FONT35[g][y] & (4 >> i))
                    {
                        int px = c * 4 + i, py = r * 6 + y + 1;
                        bmp[py * 6 + px / 8] |= (uint8_t)(0x80 >> (px % 8));
                    }
        }
    for (i = 0; (dev = maple_enum_type(i, MAPLE_FUNC_LCD)) != NULL; i++)
        vmu_draw_lcd_rotated(dev, bmp);
}

static void Dc_HangCheck(void)
{
    static int s_lastFrame = -1, s_still, s_reports;
    const irq_context_t* c;
    const uint32_t*      sp;
    int                  i, n;

    if (!s_gameThd || g_Nv2aFrameCount != s_lastFrame)
    {
        s_lastFrame = g_Nv2aFrameCount;
        s_still     = 0;
        return;
    }
    if (++s_still < 5 || s_reports >= 6 || (s_still % 5) != 0)
        return;
    s_reports++;
    c = &s_gameThd->context;
    dbglog(DBG_CRITICAL, "[HANG] no frame for %d s: PC=%08lx PR=%08lx SP=%08lx SR=%08lx\n", s_still,
           (unsigned long)c->pc, (unsigned long)c->pr, (unsigned long)c->r[15], (unsigned long)c->sr);
    SH_DBG("[HANG] no frame for %d s: PC=%08lx PR=%08lx SP=%08lx", s_still,
           (unsigned long)c->pc, (unsigned long)c->pr, (unsigned long)c->r[15]);
    sp = (const uint32_t*)(c->r[15] & ~3u);
    for (i = 0, n = 0; i < 512 && n < 16; i++)
    {
        uint32_t v = sp[i];
        if (v >= 0x8C010000u && v < (uint32_t)&_etext && !(v & 1))
        {
            dbglog(DBG_CRITICAL, "[HANG]   stack %08lx\n", (unsigned long)v);
            SH_DBG("[HANG]   stack %08lx", (unsigned long)v);
            n++;
        }
    }
    {
        /* Two rows: PC/PR, then the first return addresses found on the stack. */
        static char head[80], head2[80];
        int         len = 0;
        snprintf(head, sizeof(head), "HANG %ds PC %08lx PR %08lx", s_still, (unsigned long)c->pc,
                 (unsigned long)c->pr);
        head2[0] = '\0';
        for (i = 0, n = 0; i < 512 && n < 8; i++)
        {
            uint32_t v = sp[i];
            if (v >= 0x8C010000u && v < (uint32_t)&_etext && !(v & 1))
            {
                len += snprintf(head2 + len, sizeof(head2) - len, "%08lx ", (unsigned long)v);
                n++;
            }
        }
        ShDc_LogDumpVmu();
        Dc_HangScreen(head, head2);
    }
    ShDc_LogDumpVmu();
}
#endif

static void* Dc_StackMonitor(void* arg)
{
    size_t   last     = 0;
    uint32_t lastHead = 0;
    int      tick     = 0;
    (void)arg;

    for (;;)
    {
#if defined(SH_DC_DEBUG)
        if (++tick % SH_DC_VMU_LOG_PERIOD == 0 && g_ShDcLogRing.head != lastHead)
        {
            lastHead = g_ShDcLogRing.head;
            ShDc_LogDumpVmu();
        }
#else
        (void)tick; (void)lastHead;
#endif
#if defined(SH_DC_DEBUG)
        Dc_HangCheck();
        if ((tick & 1) == 0)
            Dc_VmuStatus();
#endif
        McardDc_Poll();
        size_t hw = Dc_StackHighWater();
        if (hw != last)
        {
            SH_DBG("[STACK] game thread high-water %u / %u KB", (unsigned)(hw / 1024),
                   (unsigned)(SH_GAME_STACK_SIZE / 1024));
            if (hw > (SH_GAME_STACK_SIZE * 7) / 8)
                SH_DBG("[STACK] WARNING: above 7/8 of the game stack");
            last = hw;
        }
        thd_sleep(1000);
    }
    return NULL;
}

/* --------------------------------------------------------------- data */

static void Sh_InitGameData(void)
{
    PsxMemory_Init();
    SH_DBG("[SH-DC] PSX RAM @ %p", (void*)g_PsxRam);

    PcPort_InitCharaAnimInfo();
    PcPort_InitSdBuffers();
    AsRodata_Reformat();

    GroanerAnimInfos_Init();
    BloodsuckerAnimInfos_Init();
    BloodyLisaAnimInfos_Init();
    AlessaAnimInfos_Init();
    GhostChildAlessaAnimInfos_Init();
    LisaAnimInfos_Init();
    KaufmannAnimInfos_Init();
    DahliaAnimInfos_Init();
    CatAnimInfos_Init();
    PuppetNurseData_Init();
    LarvalStalkerAnimInfos_Init();
    HangedScratcherAnimInfos_Init();
    CreeperAnimInfos_Init();
    SplitHeadAnimInfos_Init();
    RomperAnimInfos_Init();
    LockerDeadBodyAnimInfos_Init();
    TwinfeelerAnimInfos_Init();
    FloatstingerAnimInfos_Init();
    MonsterCybilAnimInfos_Init();
    FlaurosAnimInfos_Init();
    ParasiteAnimInfos_Init();
    GhostDoctorAnimInfos_Init();
    BloodyIncubatorAnimInfos_Init();
    IncubatorAnimInfos_Init();
    LittleIncubusAnimInfos_Init();
    IncubusAnimInfos_Init();
    Unkkown23AnimInfos_Init();
    Map6S04ExtraAnimInfos_Init();

    g_OvlDynamic             = PSX_ADDR(0x000C9578);
    g_OvlBodyprog            = PSX_ADDR(0x00024B60);
    g_Demo_PlayFileBufferPtr = PSX_ADDR(0x000F5E00);

    D_800ED230[0] = PSX_ADDR(0x00185600);
    D_800ED230[1] = PSX_ADDR(0x00180600);

    SH_DBG("[SH-DC] game data initialised");
}

/* Proves the fault reporting end to end; never on in a normal build.
 *   SH_DC_FAULT_TEST=1  misaligned 32-bit read   -> address error, PC + addr
 *   SH_DC_FAULT_TEST=2  write to raw PSX address -> UBC break, PC */
#if defined(SH_DC_FAULT_TEST)
static void Dc_FaultTest(void)
{
    static volatile uint8_t buf[8] __attribute__((aligned(4))) =
        { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
    SH_DBG("[SH-DC] fault self-test %d", SH_DC_FAULT_TEST);
    SH_DebugLogFlush();
#if SH_DC_FAULT_TEST == 1
    {
        /* Laundered through a volatile so GCC cannot prove the misalignment
         * and split the load into bytes, which it does for a visible buf+1. */
        volatile uintptr_t p = (uintptr_t)buf + 1;
        SH_DBG("[SH-DC] misaligned u32 read at +1 = %08lx (x86-like 55443322, aligned-down 44332211)",
               (unsigned long)*(volatile uint32_t*)p);
        p = (uintptr_t)buf + 1;
        SH_DBG("[SH-DC] misaligned u16 read at +1 = %04x (x86-like 3322, aligned-down 2211)",
               (unsigned)*(volatile uint16_t*)p);
    }
#else
    {
        volatile uintptr_t p = 0x80123450u;
        *(volatile uint32_t*)p = 0xDEADBEEF;
    }
#endif
    SH_DBG("[SH-DC] fault self-test did NOT trap");
}
#endif

static void* Dc_GameThread(void* arg)
{
    (void)arg;

#if defined(SH_DC_FAULT_TEST)
    Dc_FaultTest();
#endif

    Gte_SelfTest();
    ShDc_GteInlineTest();
    Cd_DcInit();
    McardDc_Load();
    Mcard_XboxInit();
    Sh_InitGameData();
    Fs_InitFileTableForRegion(0 /* Region_USA */);
    SpuInit();
    {
        extern int ShDc_XaInit(void);
        ShDc_XaInit();
    }
    ResetGraph(0);
    SetGraphDebug(0);
    Fs_QueueInitialize();
    GpuNv2a_Init();
    Dc_MemReport("pre-MainLoop");

    SH_DBG("[SH-DC] subsystems up; entering MainLoop");
    SH_DebugLogFlush();
    GpuNv2a_FrameBegin();
    MainLoop();

    SH_DBG("[SH-DC] MainLoop returned (unexpected)");
    return NULL;
}

int main(int argc, char** argv)
{
    kthread_attr_t attr;
    kthread_t*     game;
    kthread_t*     mon;
    (void)argc; (void)argv;

    SH_DebugLogInit();
    SH_DBG("[SH-DC] Silent Hill (Dreamcast) booting, built " __DATE__ " " __TIME__);
    SH_DBG("[MEM] text..%08lx image end..%08lx",
           (unsigned long)(uintptr_t)&_etext, (unsigned long)(uintptr_t)end);

    Crash_DcInstall();
    Dc_ClockInit();

    XboxConfig_ApplyOverrides();

    s_gameStack = memalign(32, SH_GAME_STACK_SIZE);
    if (!s_gameStack)
    {
        SH_DBG("[SH-DC] FATAL: cannot allocate %u KB game stack", SH_GAME_STACK_SIZE / 1024);
        return 1;
    }
    {
        size_t i;
        for (i = 0; i < SH_GAME_STACK_SIZE / 4; i++)
            s_gameStack[i] = SH_STACK_PAINT;
    }
    Dc_MemReport("boot");

    memset(&attr, 0, sizeof(attr));
    attr.stack_size = SH_GAME_STACK_SIZE;
    attr.stack_ptr  = s_gameStack;
    attr.prio       = PRIO_DEFAULT;
    attr.label      = "sh-game";
    game = thd_create_ex(&attr, Dc_GameThread, NULL);
#if defined(SH_DC_DEBUG)
    s_gameThd = game;
#endif
    if (!game)
    {
        SH_DBG("[SH-DC] FATAL: thd_create_ex failed");
        return 1;
    }

    memset(&attr, 0, sizeof(attr));
    attr.create_detached = true;
    /* Above the game: it sleeps almost always, and must not starve behind
     * the game thread's busy vblank wait. */
    attr.prio            = PRIO_DEFAULT - 1;
    attr.label           = "sh-stackmon";
    mon = thd_create_ex(&attr, Dc_StackMonitor, NULL);
    (void)mon;

    Prof_DcStart();
    thd_join(game, NULL);
    return 0;
}
