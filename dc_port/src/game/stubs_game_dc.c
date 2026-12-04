/*
 * stubs_game_dc.c - step-2 placeholders that need psyq/decomp types.
 *
 * Game side of the include firewall (no KOS). Each block here is replaced by a
 * real implementation in a later step:
 *   CD   -> reads come from dc_port/src/cd_dc.c (sector pack); full GD-ROM
 *           backend incl. XA in step 4
 *
 * CD commands complete at once, as on the Xbox port (cd_xbox.c).
 */
#include <string.h>

#include "game.h"
#include "bodyprog/bodyprog.h"
#include "bodyprog/map/map.h"
#include "sh_log.h"

#include <libcd.h>

/* ----------------------------------------------------------------- CD */

int      g_PsxCdHeadLba   = 0;
unsigned g_PsxCdHeadEpoch = 0;
static int s_curSector;

static int EncodeBcd(int v) { return ((v / 10) << 4) | (v % 10); }
static int DecodeBcd(int v) { return ((v >> 4) * 10) + (v & 0xF); }

CdlLOC* CdIntToPos(int i, CdlLOC* p)
{
    i += 150;
    p->sector = EncodeBcd(i % 75);
    p->second = EncodeBcd((i / 75) % 60);
    p->minute = EncodeBcd((i / 75) / 60);
    return p;
}

int CdControl(unsigned char com, unsigned char* param, unsigned char* result)
{
    (void)result;
    if ((com == CdlSetloc || com == CdlSeekL || com == CdlSeekP) && param)
    {
        const CdlLOC* l = (const CdlLOC*)param;
        int           lba = 75 * (60 * DecodeBcd(l->minute) + DecodeBcd(l->second)) +
                            DecodeBcd(l->sector) - 150;
        if (com == CdlSetloc)
            s_curSector = lba;
        g_PsxCdHeadLba = lba;
        g_PsxCdHeadEpoch++;
    }
    return 1;
}

int CdControlB(unsigned char com, unsigned char* param, unsigned char* result)
{
    return CdControl(com, param, result);
}

extern int ShDc_DiscRead(int lba, int count, void* buf);

int CdRead(int sectors, u_long* buf, int mode)
{
    (void)mode;
    if (buf && sectors > 0)
        ShDc_DiscRead(s_curSector, sectors, buf);
    s_curSector    += sectors;
    g_PsxCdHeadLba += sectors;
    g_PsxCdHeadEpoch++;
    return 1;
}

int CdReadSync(int mode, u_char* result) { (void)mode; (void)result; return 0; }
int CdSync(int mode, u_char* result)     { (void)mode; (void)result; return CdlComplete; }

/* --------------------------------------------------------------- maps */

/* All 42 overlays are linked in (SH_STATIC_MAPS); xbox_port/src/map_xbox.c
 * holds the table and MapRegistry_*. This is the lookup pc_chara_pool.c uses
 * under SH_STATIC_MAPS. There is no "chara_global" overlay on consoles (the
 * Xbox config keeps globalCharaPool off), so that name finds nothing. */
#include "map_static_registry.h"

s_MapOverlayHdr* MapStatic_Find(const char* name)
{
    extern int              MapRegistry_FindByName(const char* name);
    extern int              MapXbox_OverlayIsLinked(int mapIdx);
    extern s_MapOverlayHdr* MapXbox_Header(int mapIdx);
    int                     id = MapRegistry_FindByName(name);

    if (id < 0 || !MapXbox_OverlayIsLinked(id))
        return NULL;
    return MapXbox_Header(id);
}
