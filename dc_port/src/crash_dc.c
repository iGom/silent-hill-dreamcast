/*
 * crash_dc.c - Dreamcast fault reporting.
 *
 * Two classes of fault matter on this target that PC/Xbox never saw:
 *
 *  1. Misaligned 16/32-bit access. x86 fixes it up silently; the SH4 raises a
 *     data address error. Typical source: a disc structure (IPD/ILM/TIM/DMS/VAB)
 *     read through a cast pointer at an odd offset.
 *
 *  2. A raw PSX address (0x80xxxxxx) that escaped PSX_ADDR(). On the DC that is
 *     P1 over the BOOT ROM, not RAM (RAM is 0x8C000000), so the access does not
 *     fault: reads return BIOS bytes and writes vanish. The UBC watches exactly
 *     that 2 MB window so it is caught at the instruction instead.
 *
 * Everything is reported through dbglog, which is safe in exception context
 * and goes straight to the dcload console.
 */
#include <kos.h>
#include <arch/irq.h>
#include <dc/ubc.h>
#include <stdio.h>
#include <stdarg.h>

extern void SH_DebugLogFlush(void);
extern void ShDc_LogRingWrite(const char* buf, int n);

/* dbglog for the dcload/SCIF console plus the RAM log ring, so a crash report
 * can be read back from a hung machine (dc_port/tools/flycast_log.sh). */
static void Crash_Printf(const char* fmt, ...)
{
    static char buf[256];
    va_list     ap;
    int         n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if (n >= (int)sizeof(buf))
        n = (int)sizeof(buf) - 1;
    ShDc_LogRingWrite(buf, n);
    dbglog(DBG_CRITICAL, "%s", buf);
}

#define SH4_TEA     (*(volatile uint32_t*)0xFF00000C)
#define SH4_EXPEVT  (*(volatile uint32_t*)0xFF000024)

static volatile int s_inFault;

static const char* Crash_Name(irq_t code)
{
    switch (code)
    {
        case EXC_DATA_ADDRESS_READ:  return "address error (read / instruction fetch)";
        case EXC_DATA_ADDRESS_WRITE: return "address error (write)";
        case EXC_ILLEGAL_INSTR:      return "illegal instruction";
        case EXC_SLOT_ILLEGAL_INSTR: return "slot illegal instruction";
        case EXC_GENERAL_FPU:        return "FPU exception";
        case EXC_SLOT_FPU:           return "slot FPU exception";
        case EXC_DTLB_MISS_READ:     return "TLB miss (read)";
        case EXC_DTLB_MISS_WRITE:    return "TLB miss (write)";
        default:                     return "exception";
    }
}

static void Crash_Dump(const char* what, uint32_t addr, const irq_context_t* ctx)
{
    int i;

    Crash_Printf("\n[FATAL] %s\n", what);
    Crash_Printf("[FATAL] PC=%08lx  addr=%08lx  PR=%08lx  SP=%08lx  SR=%08lx\n",
           (unsigned long)ctx->pc, (unsigned long)addr, (unsigned long)ctx->pr,
           (unsigned long)ctx->r[15], (unsigned long)ctx->sr);
    if (addr & 1)
        Crash_Printf("[FATAL] addr is odd: misaligned 16/32-bit access\n");
    else if (addr & 3)
        Crash_Printf("[FATAL] addr not 4-aligned: misaligned 32-bit access\n");
    if (addr >= 0x80000000u && addr < 0x80200000u)
        Crash_Printf("[FATAL] addr is in PSX RAM space: missing PSX_ADDR()?\n");
    for (i = 0; i < 16; i += 4)
        Crash_Printf("[FATAL] r%-2d=%08lx r%-2d=%08lx r%-2d=%08lx r%-2d=%08lx\n",
               i, (unsigned long)ctx->r[i], i + 1, (unsigned long)ctx->r[i + 1],
               i + 2, (unsigned long)ctx->r[i + 2], i + 3, (unsigned long)ctx->r[i + 3]);

    /* Word-sized scan of the stack for things that look like return addresses:
     * no frame pointers in -O builds, so this is the only backtrace available.
     * Resolve with: sh-elf-addr2line -f -e silenthill.elf <addr> */
    {
        const uint32_t* sp = (const uint32_t*)(ctx->r[15] & ~3u);
        int             n  = 0;

        Crash_Printf("[FATAL] stack code addresses:");
        for (i = 0; i < 256 && n < 16; i++)
        {
            uint32_t v = sp[i];
            if (v >= 0x8C010000u && v < (uint32_t)&_etext && !(v & 1))
            {
                Crash_Printf(" %08lx", (unsigned long)v);
                n++;
            }
        }
        Crash_Printf("\n");
    }
}

static void Crash_Halt(void)
{
    Crash_Printf("[FATAL] halted.\n");
    for (;;)
        ;
}

extern int ShDc_LogDumpVmu(void);

/* The VMU is on the maple bus, which needs interrupts: it cannot be written
 * from inside the exception. So the handler rewrites the faulting thread's PC
 * to land here, in ordinary thread context, which saves the log and parks. */
static void Crash_Park(void)
{
#if defined(SH_DC_DEBUG)
    int rc = ShDc_LogDumpVmu();
#else
    int rc = -1;
#endif
    Crash_Printf("[FATAL] log %s to /vmu/a1/SHDCLOG; thread parked.\n",
                 rc == 0 ? "saved" : "NOT saved (release build)");
#if defined(SH_DC_DEBUG)
    ShDc_LogDumpVmu();
#endif
    for (;;)
        thd_sleep(1000);
}

static void Crash_ParkThread(irq_context_t* ctx)
{
    ctx->pc     = (uint32_t)Crash_Park;
    ctx->r[15] &= ~7u;
}

/* ------------------------------------------------ misaligned fixup
 * The PS1 code base stores 32-bit GTE results (SXY pairs) into 2-aligned
 * DVECTORs and similar; the PS1 compiler happened to align them, GCC does
 * not, and the SH4 raises an address error that Flycast never does. Instead
 * of dying, emulate the one load/store byte-wise and resume. Covers the
 * mov.w/mov.l/fmov.s addressing forms GCC emits, also in the delay slot of a
 * branch (then the branch is emulated too). Each new site is logged once. */
static uint32_t Fix_Load(uint32_t a, int size)
{
    const volatile uint8_t* p = (const volatile uint8_t*)a;
    uint32_t                v = 0;
    int                     i;
    for (i = size - 1; i >= 0; i--)
        v = (v << 8) | p[i];
    if (size == 2)
        v = (uint32_t)(int32_t)(int16_t)v;
    return v;
}

static void Fix_Store(uint32_t a, uint32_t v, int size)
{
    volatile uint8_t* p = (volatile uint8_t*)a;
    int               i;
    for (i = 0; i < size; i++, v >>= 8)
        p[i] = (uint8_t)v;
}

/* Emulates one memory op; 0 if it is not a form we handle. */
static int Fix_MemOp(irq_context_t* c, uint16_t op)
{
    uint32_t* r  = c->r;
    int       n  = (op >> 8) & 15, m = (op >> 4) & 15, d = op & 15;
    int       fpOk = !(c->fpscr & ((1u << 20) | (1u << 21)));   /* SZ = 0, FR = 0 */

    switch (op >> 12)
    {
        case 0x0:
            switch (op & 15)
            {
                case 0x5: Fix_Store(r[n] + r[0], r[m], 2); return 1;
                case 0x6: Fix_Store(r[n] + r[0], r[m], 4); return 1;
                case 0xD: r[n] = Fix_Load(r[m] + r[0], 2); return 1;
                case 0xE: r[n] = Fix_Load(r[m] + r[0], 4); return 1;
            }
            return 0;
        case 0x1: Fix_Store(r[n] + d * 4u, r[m], 4); return 1;
        case 0x2:
            switch (op & 15)
            {
                case 0x1: Fix_Store(r[n], r[m], 2); return 1;
                case 0x2: Fix_Store(r[n], r[m], 4); return 1;
                case 0x5: r[n] -= 2; Fix_Store(r[n], r[m], 2); return 1;
                case 0x6: r[n] -= 4; Fix_Store(r[n], r[m], 4); return 1;
            }
            return 0;
        case 0x5: r[n] = Fix_Load(r[m] + d * 4u, 4); return 1;
        case 0x6:
            switch (op & 15)
            {
                case 0x1: r[n] = Fix_Load(r[m], 2); return 1;
                case 0x2: r[n] = Fix_Load(r[m], 4); return 1;
                case 0x5: { uint32_t a = r[m]; if (n != m) r[m] += 2; r[n] = Fix_Load(a, 2); return 1; }
                case 0x6: { uint32_t a = r[m]; if (n != m) r[m] += 4; r[n] = Fix_Load(a, 4); return 1; }
            }
            return 0;
        case 0x8:
            if (((op >> 8) & 15) == 0x1) { Fix_Store(r[m] + (op & 15) * 2u, r[0], 2); return 1; }
            if (((op >> 8) & 15) == 0x5) { r[0] = Fix_Load(r[m] + (op & 15) * 2u, 2); return 1; }
            return 0;
        case 0xF:
            if (!fpOk)
                return 0;
            switch (op & 15)
            {
                case 0x6: c->fr[n] = Fix_Load(r[m] + r[0], 4); return 1;
                case 0x7: Fix_Store(r[n] + r[0], c->fr[m], 4); return 1;
                case 0x8: c->fr[n] = Fix_Load(r[m], 4); return 1;
                case 0x9: c->fr[n] = Fix_Load(r[m], 4); r[m] += 4; return 1;
                case 0xA: Fix_Store(r[n], c->fr[m], 4); return 1;
                case 0xB: r[n] -= 4; Fix_Store(r[n], c->fr[m], 4); return 1;
            }
            return 0;
    }
    return 0;
}

/* Branch at pc whose delay slot faulted: new pc, or 0 if not a delayed branch. */
static uint32_t Fix_BranchTarget(irq_context_t* c, uint16_t op, uint32_t pc)
{
    uint32_t* r = c->r;
    int       n = (op >> 8) & 15;
    int32_t   d12 = (int32_t)((uint32_t)(op & 0xFFF) << 20) >> 19;   /* disp*2, signed */
    int32_t   d8  = (int32_t)(int8_t)(op & 0xFF) * 2;
    int       t   = c->sr & 1;

    if (op == 0x000B)                         return c->pr;                     /* rts   */
    if ((op & 0xF0FF) == 0x402B)              return r[n];                      /* jmp   */
    if ((op & 0xF0FF) == 0x400B) { c->pr = pc + 4; return r[n]; }               /* jsr   */
    if ((op & 0xF000) == 0xA000)              return pc + 4 + (uint32_t)d12;    /* bra   */
    if ((op & 0xF000) == 0xB000) { c->pr = pc + 4; return pc + 4 + (uint32_t)d12; } /* bsr */
    if ((op & 0xF0FF) == 0x0023)              return pc + 4 + r[n];             /* braf  */
    if ((op & 0xF0FF) == 0x0003) { c->pr = pc + 4; return pc + 4 + r[n]; }      /* bsrf  */
    if ((op & 0xFF00) == 0x8D00)              return t ? pc + 4 + (uint32_t)d8 : pc + 4; /* bt/s */
    if ((op & 0xFF00) == 0x8F00)              return t ? pc + 4 : pc + 4 + (uint32_t)d8; /* bf/s */
    return 0;
}

/* Read by the debug VMU heartbeat (main_dc.c): every emulated access and the
 * distinct sites, so they can be fixed at the source. */
volatile uint32_t g_DcAlignFixes;
uint32_t          g_DcAlignSites[32];
volatile int      g_DcAlignSiteCount;

static int Fix_Misaligned(irq_context_t* c)
{
    uint32_t* s_sites  = g_DcAlignSites;
    int       s_nSites = g_DcAlignSiteCount;
    uint32_t        pc = c->pc, next, faultPc = pc;
    uint16_t        op = *(const uint16_t*)pc;
    int             i, known = 0;

    next = Fix_BranchTarget(c, op, pc);
    if (next)
    {
        faultPc = pc + 2;
        if (!Fix_MemOp(c, *(const uint16_t*)(pc + 2)))
            return 0;
        /* The branch reads its registers before the slot runs; only a slot
         * that changes the branch register would differ, and GCC never emits
         * that. */
        c->pc = next;
    }
    else
    {
        if (!Fix_MemOp(c, op))
            return 0;
        c->pc = pc + 2;
    }
    g_DcAlignFixes++;
    for (i = 0; i < s_nSites; i++)
        known |= s_sites[i] == faultPc;
    if (!known && s_nSites < 32)
    {
        s_sites[s_nSites] = faultPc;
        g_DcAlignSiteCount = s_nSites + 1;
#if defined(SH_DC_DEBUG)
        /* The serial console is synchronous (~6 ms a line): debug builds only. */
        Crash_Printf("[ALIGN] misaligned access emulated at PC=%08lx (addr %08lx)\n",
                     (unsigned long)faultPc, (unsigned long)SH4_TEA);
#endif
    }
    return 1;
}

static void Crash_Handler(irq_t code, irq_context_t* ctx, void* data)
{
    uint32_t tea = SH4_TEA;
    (void)data;

    if ((code == EXC_DATA_ADDRESS_READ || code == EXC_DATA_ADDRESS_WRITE) && (tea & 0xE0000000u) == 0x80000000u &&
        tea != ctx->pc && Fix_Misaligned(ctx))
        return;

    if (s_inFault)
        Crash_Halt();
    s_inFault = 1;

    Crash_Dump(Crash_Name(code), tea, ctx);
    Crash_ParkThread(ctx);
}

/* Operand breaks are taken AFTER the instruction completes, so ctx->pc is the
 * next instruction; the offending one is at pc-2 (or in the branch delay slot
 * just before that). One hit per site is enough, and halting is the point:
 * whatever wrote into boot ROM has already lost its data. */
static bool Crash_PsxAddrBreak(const ubc_breakpoint_t* bp, const irq_context_t* ctx, void* data)
{
    (void)bp; (void)data;

    if (s_inFault)
        Crash_Halt();
    s_inFault = 1;

    Crash_Dump("access to raw PSX address (0x80000000-0x801FFFFF) -- missing PSX_ADDR()",
               0x80000000u, ctx);
    Crash_Printf("[FATAL] offending instruction is at PC-2 = %08lx\n",
           (unsigned long)(ctx->pc - 2));
    Crash_ParkThread((irq_context_t*)ctx);
    return true;
}

static ubc_breakpoint_t s_psxLo = {
    .address      = (void*)0x80000000,
    .address_mask = ubc_address_mask_20,
    .access       = ubc_access_operand,
};
static ubc_breakpoint_t s_psxHi = {
    .address      = (void*)0x80100000,
    .address_mask = ubc_address_mask_20,
    .access       = ubc_access_operand,
};

void Crash_DcInstall(void)
{
    static const irq_t codes[] = {
        EXC_DATA_ADDRESS_READ, EXC_DATA_ADDRESS_WRITE,
        EXC_ILLEGAL_INSTR, EXC_SLOT_ILLEGAL_INSTR,
        EXC_GENERAL_FPU, EXC_SLOT_FPU,
        EXC_DTLB_MISS_READ, EXC_DTLB_MISS_WRITE,
    };
    size_t i;

    for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
        irq_set_handler(codes[i], Crash_Handler, NULL);

    if (!ubc_add_breakpoint(&s_psxLo, Crash_PsxAddrBreak, NULL) ||
        !ubc_add_breakpoint(&s_psxHi, Crash_PsxAddrBreak, NULL))
        Crash_Printf("[CRASH] UBC watch on PSX RAM space NOT installed\n");
    else
        Crash_Printf("[CRASH] UBC watching 0x80000000-0x801FFFFF (raw PSX addresses)\n");
}
