/*
 * stubs_dc.c - step-2 placeholders on the KOS side of the include firewall.
 *
 *   audio / XA / FMV         -> step 6, AICA
 *   PC-only features (RetroAchievements, debug overlay) stay stubbed.
 * Video lives in gpu_pvr.c.
 */
#include <kos.h>
#include <malloc.h>
#include <stdint.h>

#include "sh_log.h"

extern void SH_DebugLogFlush(void);
extern unsigned long long ShDc_TimeNs(void);

/* -------------------------------------------------------------- audio */

void Audio_XboxPump(void) { }

/* XaPlayer_*: xa_dc.c */

/* FMV_Play: fmv_dc.c */

/* ------------------------------------------------------------- system */

unsigned Xbox_MemFreeKB(void)
{
    struct mallinfo mi  = mallinfo();
    uintptr_t       brk = (uintptr_t)sbrk(0);
    uintptr_t       top = 0x8D000000u - THD_KERNEL_STACK_SIZE;

    return (unsigned)(((top - brk) + (uintptr_t)mi.fordblks) / 1024);
}

void Xbox_MemReport(const char* tag)
{
    struct mallinfo mi = mallinfo();
    SH_DBG("[MEM] %s: heap used %d KB, free %u KB", tag ? tag : "?", mi.uordblks / 1024,
           Xbox_MemFreeKB());
}

void Xbox_QuitToDashboard(void)
{
    SH_DBG("[SYS] quit requested; returning to BIOS menu");
    SH_DebugLogFlush();
    arch_menu();
}

/* ------------------------------------------- PC-only features (none) */

void DbgOverlay_XboxRender(void) { }
void Pc_Ra_Update(void) { }
void Pc_Ra_StatusToast(void) { }
void RaBadge_RenderDirect(void) { }
void Pc_RaBrowser_Open(void) { }
int  Pc_RaBrowser_IsOpen(void) { return 0; }
void Pc_RaBrowser_Update(int closeRequested, int up, int down, int confirm)
{
    (void)closeRequested; (void)up; (void)down; (void)confirm;
}
