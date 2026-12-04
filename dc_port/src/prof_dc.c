/*
 * prof_dc.c - statistical PC profiler for debug builds (SH_DC_PROF=<s>).
 *
 * TMU1 interrupts at 997 Hz (prime, so it cannot phase-lock with the 60 Hz
 * frame) from <s> seconds after boot for SH_DC_PROF_SECS seconds. Each tick
 * adds the interrupted PC to a histogram of 64-byte .text buckets; at the end
 * the hottest buckets go to the log as [PROF] lines, which
 * dc_port/tools/prof_report.sh resolves to functions with addr2line.
 *
 * TMU1 is otherwise only used by KOS's timer_spin_sleep; if anything calls it
 * while profiling, sampling stops and the sample count in the report says so.
 */
#if defined(SH_DC_DEBUG) && defined(SH_DC_PROF)
#include <kos.h>
#include <arch/timer.h>
#include <arch/irq.h>
#include <stdint.h>
#include <string.h>

#include "sh_log.h"

#ifndef SH_DC_PROF_SECS
#define SH_DC_PROF_SECS 20
#endif

#define TEXT_BASE   0x8C010000u
#define BUCKET_SHIFT 6
#define BUCKETS     (2u * 1024u * 1024u >> BUCKET_SHIFT)   /* covers 2 MB of text */

static uint16_t          s_hist[BUCKETS];
static volatile uint32_t s_samples, s_outside;
static volatile int      s_running;

static void Prof_Tick(irq_t code, irq_context_t* ctx, void* data)
{
    uint32_t pc = ctx->pc;
    (void)code; (void)data;

    timer_clear(TMU1);
    s_samples++;
    if (pc >= TEXT_BASE && pc < (uint32_t)&_etext)
    {
        uint32_t b = (pc - TEXT_BASE) >> BUCKET_SHIFT;
        if (b < BUCKETS && s_hist[b] != 0xFFFF)
            s_hist[b]++;
    }
    else
        s_outside++;
}

static void Prof_Report(void)
{
    int      n, i;
    uint32_t total = s_samples;

    SH_DBG("[PROF] %lu samples over %d s (%lu outside .text)", (unsigned long)total,
           SH_DC_PROF_SECS, (unsigned long)s_outside);
    for (n = 0; n < 400; n++)
    {
        uint32_t best = 0, bi = 0;
        for (i = 0; i < (int)BUCKETS; i++)
            if (s_hist[i] > best)
            {
                best = s_hist[i];
                bi   = (uint32_t)i;
            }
        if (best == 0)
            break;
        SH_DBG("[PROF] %08lx %u", (unsigned long)(TEXT_BASE + (bi << BUCKET_SHIFT)), (unsigned)best);
        s_hist[bi] = 0;
    }
}

static void* Prof_Thread(void* arg)
{
    (void)arg;
#if SH_DC_PROF == 0
    /* PROF=0: start on the first slow stretch (gpu_pvr.c sets the flag when
     * 300 frames take over 9.5 s, i.e. under ~32 fps). */
    {
        extern volatile int g_DcProfSlow;
        while (!g_DcProfSlow)
            thd_sleep(500);
    }
#else
    thd_sleep(SH_DC_PROF * 1000);
#endif

    memset(s_hist, 0, sizeof(s_hist));
    irq_set_handler(EXC_TMU1_TUNI1, Prof_Tick, NULL);
    timer_prime(TMU1, 997, 1);
    timer_start(TMU1);
    s_running = 1;
    SH_DBG("[PROF] sampling started");

    thd_sleep(SH_DC_PROF_SECS * 1000);

    timer_stop(TMU1);
    timer_disable_ints(TMU1);
    irq_set_handler(EXC_TMU1_TUNI1, NULL, NULL);
    s_running = 0;
    Prof_Report();
    {
        /* The report must reach the VMU before later log lines push it out of
         * the dumped tail. */
        extern int ShDc_LogDumpVmu(void);
        ShDc_LogDumpVmu();
    }
    return NULL;
}

void Prof_DcStart(void)
{
    kthread_attr_t attr;
    memset(&attr, 0, sizeof(attr));
    attr.create_detached = true;
    attr.prio            = PRIO_DEFAULT - 1;
    attr.label           = "sh-prof";
    thd_create_ex(&attr, Prof_Thread, NULL);
}
#else
void Prof_DcStart(void) { }
#endif
