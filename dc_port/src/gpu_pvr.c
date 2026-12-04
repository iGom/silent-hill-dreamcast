/*
 * gpu_pvr.c - xbox_port/include/gpu_nv2a.h on the Dreamcast PowerVR (CLX2).
 *
 * gpu_xbox.c walks the PSX ordering table and hands this file triangles in
 * window space (640x480), PSX blend modes and texture bindings. Three things
 * shape the design:
 *
 *  ORDER. The PSX has no Z: what is drawn later covers what was drawn earlier,
 *  in OT order. Everything therefore goes into the translucent list with
 *  autosort disabled (presort: the PVR draws it in submission order) and the
 *  depth test set to ALWAYS. One list, so no list boundary can reorder prims.
 *
 *  TEXTURES. A PSX texture page becomes a NATIVE paletted PVR texture in PVR
 *  VRAM: 4-bit pages as PAL4 (32 KB), 8-bit pages as PAL8 (64 KB), twiddled,
 *  built from the emulated PSX VRAM (psx_vram.c) and dropped when psx_vram.c
 *  reports a write over the page. Nothing decoded to ARGB lives in main RAM.
 *  16-bit pages, and CLUTs that do not fit this frame's palette RAM, use
 *  ARGB1555 pages instead (128 KB, also PVR VRAM).
 *
 *  PALETTES. A cache over palette RAM (1024 ARGB1555 entries, read at render
 *  time): a CLUT keeps its 16-entry slot (4-bit) or 256-entry bank (8-bit)
 *  across frames and is only written into slots no in-flight frame uses, so
 *  palettes never make the CPU wait for the PVR (see Pvr_GetPalette).
 *  Texture uploads wait for the previous frame's render (Pvr_WaitIdleOnce).
 *
 * Blend: PSX ABR 0 (B/2+F/2), 1 (B+F) and 3 (B+F/4) map directly. ABR 2
 * (B-F) does not exist on the PVR; it is approximated as B*(1-F)
 * (dst factor = inverse of the source colour), which darkens by the same
 * amount for small F and never brightens. Semi-transparency applies to the
 * whole primitive (the per-texel STP bit is not honoured yet).
 */
#include <kos.h>
#include <dc/pvr.h>
#include <stdint.h>
#include <string.h>

#include "sh_log.h"
#include "gpu_nv2a.h"

extern unsigned long long ShDc_TimeNs(void);
extern const uint16_t*    PsxVram_Raw(void);

#define VRAM_W 1024
#define VRAM_H 512

/* ------------------------------------------------------------ globals */

int                g_Nv2aFrameCount = 0;
int                g_Nv2aContentX   = 0;
int                g_Nv2aContentW   = 640;
int                g_Nv2aContentH   = 480;
unsigned long long g_Nv2aDrawCycles = 0;

static volatile unsigned s_vblCount;
static int               s_inited;
static int               s_inScene;
static int               s_idleThisFrame;

/* ------------------------------------------------------------ twiddle */

static uint16_t s_spread[256];

static void Pvr_InitSpread(void)
{
    int i, b;
    for (i = 0; i < 256; i++)
    {
        uint16_t v = 0;
        for (b = 0; b < 8; b++)
            v |= (uint16_t)(((i >> b) & 1) << (2 * b));
        s_spread[i] = v;
    }
}

/* PVR twiddle: y occupies the low bit of each pair. */
#define TWIDDLE(u, v) ((uint32_t)(s_spread[u] << 1) | s_spread[v])

/* ------------------------------------------------------- texture pages */

enum { KIND_PAL4 = 0, KIND_PAL8 = 1, KIND_ARGB = 2 };

#define PAGE_MAGIC 0x50565254u /* "PVRT" */
#define PAGE_N     160

typedef struct {
    uint32_t  magic;
    int       key;       /* -1 free */
    int       kind;
    int       clut;      /* ARGB pages decoded through a CLUT; -1 otherwise */
    pvr_ptr_t addr;
    int       stale;
    unsigned  lastUse;
    int       x0, y0, x1, y1;   /* PSX VRAM rect the page was built from */
    int       cx0, cy0, cx1;    /* CLUT row span (ARGB-through-CLUT pages) */
} PvrPage;

static PvrPage  s_pages[PAGE_N];
static uint8_t  s_stage[256 * 256 * 2] __attribute__((aligned(32)));
static unsigned s_uploads, s_misses, s_evicts, s_staleHits;

static int Pvr_PageBytes(int kind)
{
    return kind == KIND_PAL4 ? 256 * 256 / 2 : kind == KIND_PAL8 ? 256 * 256 : 256 * 256 * 2;
}

/* Texture uploads call this first: the previous frame may still be rendering
 * from the page being replaced. (Palettes do not need it, see Pvr_GetPalette.) */
static void Pvr_WaitIdleOnce(void)
{
    if (!s_idleThisFrame)
    {
        pvr_wait_render_done();
        s_idleThisFrame = 1;
    }
}

static inline uint16_t Psx_ToArgb1555(uint16_t c)
{
    if (c == 0)
        return 0;                                       /* PSX: 0x0000 is transparent */
    return (uint16_t)(0x8000 | ((c & 0x1F) << 10) | (c & 0x03E0) | ((c >> 10) & 0x1F));
}

static void Pvr_BuildPal4(const uint16_t* vr, int px, int py)
{
    uint8_t* d = s_stage;
    int      u, v;

    memset(d, 0, 256 * 256 / 2);
    for (v = 0; v < 256; v++)
    {
        const uint16_t* row = &vr[((py + v) & (VRAM_H - 1)) * VRAM_W];
        for (u = 0; u < 256; u++)
        {
            int      idx = (row[(px + (u >> 2)) & (VRAM_W - 1)] >> ((u & 3) * 4)) & 0xF;
            uint32_t t   = TWIDDLE(u, v);
            d[t >> 1] |= (uint8_t)(idx << ((t & 1) * 4));
        }
    }
}

static void Pvr_BuildPal8(const uint16_t* vr, int px, int py)
{
    uint8_t* d = s_stage;
    int      u, v;

    for (v = 0; v < 256; v++)
    {
        const uint16_t* row = &vr[((py + v) & (VRAM_H - 1)) * VRAM_W];
        for (u = 0; u < 256; u++)
            d[TWIDDLE(u, v)] = (uint8_t)(row[(px + (u >> 1)) & (VRAM_W - 1)] >> ((u & 1) * 8));
    }
}

/* tp: 0 = 4-bit, 1 = 8-bit, 2 = 16-bit direct. */
static void Pvr_BuildArgb(const uint16_t* vr, int px, int py, int tp, int clut)
{
    uint16_t*       d   = (uint16_t*)s_stage;
    const uint16_t* pal = &vr[((clut >> 6) & 0x1FF) * VRAM_W + (clut & 0x3F) * 16];
    int             u, v;

    for (v = 0; v < 256; v++)
    {
        const uint16_t* row = &vr[((py + v) & (VRAM_H - 1)) * VRAM_W];
        for (u = 0; u < 256; u++)
        {
            uint16_t c;
            if (tp == 0)
                c = pal[(row[(px + (u >> 2)) & (VRAM_W - 1)] >> ((u & 3) * 4)) & 0xF];
            else if (tp == 1)
                c = pal[(row[(px + (u >> 1)) & (VRAM_W - 1)] >> ((u & 1) * 8)) & 0xFF];
            else
                c = row[(px + u) & (VRAM_W - 1)];
            d[TWIDDLE(u, v)] = Psx_ToArgb1555(c);
        }
    }
}

static PvrPage* Pvr_FindPage(int key, int kind, int clut)
{
    int i;
    for (i = 0; i < PAGE_N; i++)
        if (s_pages[i].key == key && s_pages[i].kind == kind && s_pages[i].clut == clut)
            return &s_pages[i];
    return NULL;
}

/* A slot for a new page, with PVR VRAM of the right size. Never evicts a page
 * used this frame: the pending render still samples it. */
static PvrPage* Pvr_AllocPage(int kind)
{
    unsigned now   = (unsigned)g_Nv2aFrameCount;
    PvrPage* free_ = NULL;
    PvrPage* lru   = NULL;
    int      i;

    for (i = 0; i < PAGE_N; i++)
    {
        PvrPage* p = &s_pages[i];
        if (p->key == -1 && !p->addr)
        {
            if (!free_)
                free_ = p;
            continue;
        }
        if (p->key == -1 && p->kind == kind)
            return p;                               /* freed slot with matching VRAM */
        if (p->lastUse != now && (!lru || p->lastUse < lru->lastUse))
            lru = p;
    }

    if (free_)
    {
        free_->addr = pvr_mem_malloc((size_t)Pvr_PageBytes(kind));
        if (free_->addr)
        {
            free_->kind = kind;
            return free_;
        }
    }
    if (!lru)
        return NULL;
    s_evicts++;
    if (lru->kind != kind)
    {
        pvr_mem_free(lru->addr);
        lru->addr = pvr_mem_malloc((size_t)Pvr_PageBytes(kind));
        if (!lru->addr)
        {
            lru->key = -1;
            return NULL;
        }
    }
    lru->key  = -1;
    lru->kind = kind;
    return lru;
}

/* tpage word: x = bits 0-3 (64-halfword units), y = bit 4 (256 rows), tp = bits 7-8. */
static PvrPage* Pvr_GetPage(int tpage, int kind, int clut)
{
    const int key = tpage & 0x19F;
    PvrPage*  p   = Pvr_FindPage(key, kind, clut);
    int       tp  = (tpage >> 7) & 3;

    if (p && !p->stale)
    {
        p->lastUse = (unsigned)g_Nv2aFrameCount;
        return p;
    }
    if (p && p->stale)
        s_staleHits++;
    else
    {
        s_misses++;
        p = Pvr_AllocPage(kind);
        if (!p)
            return NULL;
    }

    Pvr_WaitIdleOnce();
    p->magic   = PAGE_MAGIC;
    p->key     = key;
    p->clut    = clut;
    p->x0      = (tpage & 0xF) * 64;
    p->y0      = ((tpage >> 4) & 1) * 256;
    p->x1      = p->x0 + (tp == 0 ? 64 : tp == 1 ? 128 : 256);
    p->y1      = p->y0 + 256;
    if (clut >= 0)
    {
        p->cx0 = (clut & 0x3F) * 16;
        p->cy0 = (clut >> 6) & 0x1FF;
        p->cx1 = p->cx0 + (tp == 0 ? 16 : 256);
    }
    else
        p->cx0 = p->cy0 = p->cx1 = -1;

    if (kind == KIND_PAL4)
        Pvr_BuildPal4(PsxVram_Raw(), p->x0, p->y0);
    else if (kind == KIND_PAL8)
        Pvr_BuildPal8(PsxVram_Raw(), p->x0, p->y0);
    else
        Pvr_BuildArgb(PsxVram_Raw(), p->x0, p->y0, tp, clut);
    pvr_txr_load(s_stage, p->addr, (uint32_t)Pvr_PageBytes(kind));
    s_uploads++;

    p->stale   = 0;
    p->lastUse = (unsigned)g_Nv2aFrameCount;
    return p;
}

static void Pvr_PalVramWritten(int x0, int y0, int x1, int y1);

void GpuPvr_VramWritten(int x0, int y0, int x1, int y1)
{
    int i;
    Pvr_PalVramWritten(x0, y0, x1, y1);
    for (i = 0; i < PAGE_N; i++)
    {
        PvrPage* p = &s_pages[i];
        if (p->key == -1)
            continue;
        if ((x0 < p->x1 && p->x0 < x1 && y0 < p->y1 && p->y0 < y1) ||
            (p->cx0 >= 0 && x0 < p->cx1 && p->cx0 < x1 && y0 <= p->cy0 && p->cy0 < y1))
            p->stale = 1;
    }
}

/* ------------------------------------------------------------ palettes */

/* Palette cache. Palette RAM (1024 ARGB1555 entries, read at render time) is
 * 64 slots of 16 entries; a 4-bit CLUT owns one slot, an 8-bit CLUT 16
 * aligned slots (one PAL8 bank). A CLUT keeps its slot across frames while it
 * is used, so a steady scene writes nothing. A slot is only (re)written when
 * no frame that may still be rendering uses it: lastUse < now-1, because
 * pvr_wait_ready() at the start of frame N has waited for frame N-2. A CLUT
 * rewritten in PSX VRAM while still in flight moves to a fresh slot
 * (copy-on-write); the old one is retired until it is idle. When nothing is
 * free the CLUT goes through an ARGB page instead (GetTexture). */
#define PAL_MAGIC 0x5056504Cu /* "PVPL" */
#define PAL_SLOTS 64

enum { PAL_FREE = -1, PAL_RETIRED = -2 };

typedef struct {
    uint32_t magic;
    int      key;        /* clut | bits << 16, or PAL_FREE / PAL_RETIRED */
    int      bits;
    int      bank;       /* PVR bank: 0-63 (PAL4) or 0-3 (PAL8) */
    int      slot0, nslots;
    int      cy, cx0, cx1;
    int      dirty;
    unsigned lastUse;
} PvrPal;

static PvrPal   s_pals[PAL_SLOTS];
static PvrPal*  s_slotOwner[64];
static PvrPal*  s_palMemo;
static unsigned s_palOverflow, s_palWrites, s_palRetires;

static void Pvr_PalInit(void)
{
    int i;
    memset(s_pals, 0, sizeof(s_pals));
    memset(s_slotOwner, 0, sizeof(s_slotOwner));
    for (i = 0; i < PAL_SLOTS; i++)
    {
        s_pals[i].magic = PAL_MAGIC;
        s_pals[i].key   = PAL_FREE;
    }
}

static int Pvr_PalIdle(const PvrPal* p, unsigned now)
{
    return p->lastUse + 1 < now;
}

static void Pvr_PalRelease(PvrPal* p)
{
    int i;
    for (i = 0; i < p->nslots; i++)
        s_slotOwner[p->slot0 + i] = NULL;
    p->key    = PAL_FREE;
    p->nslots = 0;
    if (s_palMemo == p)
        s_palMemo = NULL;
}

/* Frees `n` aligned slots at `first` if everything in them is idle. */
static int Pvr_PalClaim(int first, int n, unsigned now)
{
    int i;
    for (i = first; i < first + n; i++)
        if (s_slotOwner[i] && !Pvr_PalIdle(s_slotOwner[i], now))
            return 0;
    for (i = first; i < first + n; i++)
        if (s_slotOwner[i])
            Pvr_PalRelease(s_slotOwner[i]);
    return 1;
}

static int Pvr_PalFindSlots(int n, unsigned now)
{
    int first, i, best = -1;
    unsigned bestAge = 0;

    for (first = 0; first < 64; first += n)        /* unowned first */
    {
        for (i = first; i < first + n && !s_slotOwner[i]; i++)
            ;
        if (i == first + n)
            return first;
    }
    for (first = 0; first < 64; first += n)        /* then the stalest idle run */
    {
        unsigned newest = 0;
        int      ok     = 1;
        for (i = first; i < first + n; i++)
            if (s_slotOwner[i])
            {
                if (!Pvr_PalIdle(s_slotOwner[i], now)) { ok = 0; break; }
                if (s_slotOwner[i]->lastUse > newest) newest = s_slotOwner[i]->lastUse;
            }
        if (ok && (best < 0 || now - newest > bestAge))
        {
            best    = first;
            bestAge = now - newest;
        }
    }
    if (best >= 0 && Pvr_PalClaim(best, n, now))
        return best;
    return -1;
}

static void Pvr_PalWrite(PvrPal* p)
{
    const uint16_t* src = &PsxVram_Raw()[p->cy * VRAM_W + p->cx0];
    int             base = p->slot0 * 16, n = p->nslots * 16, i;
    for (i = 0; i < n; i++)
        pvr_set_pal_entry((uint32_t)(base + i), Psx_ToArgb1555(src[i]));
    p->dirty = 0;
    s_palWrites++;
}

static PvrPal* Pvr_GetPalette(int clut, int bits)
{
    unsigned now = (unsigned)g_Nv2aFrameCount;
    int      key = (clut & 0xFFFF) | (bits << 16);
    int      i, n, first;
    PvrPal*  p = NULL;

    if (s_palMemo && s_palMemo->key == key && !s_palMemo->dirty)
    {
        s_palMemo->lastUse = now;
        return s_palMemo;
    }
    for (i = 0; i < PAL_SLOTS; i++)
        if (s_pals[i].key == key)
        {
            p = &s_pals[i];
            break;
        }
    if (p && p->dirty)
    {
        if (Pvr_PalIdle(p, now))
            Pvr_PalWrite(p);                    /* nobody in flight reads it */
        else
        {
            p->key = PAL_RETIRED;               /* in flight: copy-on-write */
            s_palRetires++;
            p = NULL;
        }
    }
    if (p)
    {
        p->lastUse = now;
        s_palMemo  = p;
        return p;
    }

    n     = (bits == 4) ? 1 : 16;
    first = Pvr_PalFindSlots(n, now);
    if (first < 0)
        return NULL;
    for (i = 0; i < PAL_SLOTS && s_pals[i].key != PAL_FREE; i++)
        ;
    if (i == PAL_SLOTS)
        return NULL;
    p          = &s_pals[i];
    p->key     = key;
    p->bits    = bits;
    p->slot0   = first;
    p->nslots  = n;
    p->bank    = (bits == 4) ? first : first / 16;
    p->cy      = (clut >> 6) & 0x1FF;
    p->cx0     = (clut & 0x3F) * 16;
    p->cx1     = p->cx0 + n * 16;
    p->lastUse = now;
    for (i = first; i < first + n; i++)
        s_slotOwner[i] = p;
    Pvr_PalWrite(p);
    s_palMemo = p;
    return p;
}

static void Pvr_PalVramWritten(int x0, int y0, int x1, int y1)
{
    int i;
    for (i = 0; i < PAL_SLOTS; i++)
    {
        PvrPal* p = &s_pals[i];
        if (p->key >= 0 && y0 <= p->cy && p->cy < y1 && x0 < p->cx1 && p->cx0 < x1)
            p->dirty = 1;
    }
}

/* -------------------------------------------- psx_vram.c entry points */

const void* GpuPvr_GetPaletted(int tpage, int clut, const void** palOut)
{
    int      tp = (tpage >> 7) & 3;
    PvrPal*  pal;
    PvrPage* page;

    if (palOut)
        *palOut = NULL;
    if (!s_inited || tp >= 2 || ((clut >> 6) & 0x3FF) >= VRAM_H)
        return NULL;

    pal = Pvr_GetPalette(clut, tp == 0 ? 4 : 8);
    if (!pal)
    {
        s_palOverflow++;
        return NULL;                                    /* gpu_xbox.c falls back to GetTexture */
    }
    page = Pvr_GetPage(tpage, tp == 0 ? KIND_PAL4 : KIND_PAL8, -1);
    if (!page)
        return NULL;
    if (palOut)
        *palOut = pal;
    return page;
}

uint32_t* GpuPvr_GetTexture(int tpage, int clut)
{
    int tp = (tpage >> 7) & 3;

    if (!s_inited || ((clut >> 6) & 0x3FF) >= VRAM_H)
        return NULL;
    return (uint32_t*)Pvr_GetPage(tpage, KIND_ARGB, tp == 2 ? -1 : (clut & 0x7FFF));
}

/* -------------------------------------------------------- draw state */

static PvrPage* s_bindPage;
static PvrPal*  s_bindPal;
static float    s_uvScaleU = 1.0f, s_uvScaleV = 1.0f;
static int      s_blend;
static int      s_hdrDirty = 1;

/* Headers and vertices go to the TA through the store queues (KOS direct
 * render): no staging copy and no call per vertex. */
static pvr_dr_state_t s_dr;

#define BATCH_MAX 768
/* 768 x 64-byte vertices is 48 KB, three times the SH4 operand cache: by the
 * time a full batch was flushed its first vertices had been evicted and every
 * line was read back from RAM. Flushing at 96 keeps the batch cache-resident;
 * the header is only resent when the binding changes, so this costs nothing. */
#define BATCH_SOFT 96
static ShVertex s_batch[BATCH_MAX];
static uint8_t  s_strip4[BATCH_MAX];   /* 1 at the first vertex of a quad strip */

/* What the TA writes per frame must fit the vertex buffer: on the console an
 * overflow corrupts parameter memory and the PVR stops producing frames (a
 * black screen once the intro alley got busy; Flycast does not enforce it).
 * Every header/vertex sent is counted and a batch that would pass the budget
 * is dropped instead. The budget leaves 1/8 for the TA's own per-polygon
 * data. */
#define PVR_VTX_BUF (512 * 1024)
#define VTX_BUDGET  (PVR_VTX_BUF / 8 * 7)
static uint32_t s_vtxBytes, s_vtxMax;
static unsigned s_vtxOverflows;
static int      s_batchN;
static unsigned s_trisFrame, s_trisDropped;
static unsigned s_heldEmpty;    /* empty frames not presented (see FrameEnd) */
static int      s_blitThisFrame; /* FreezeBlit drew this scene */

/* pvr_poly_cxt_* + pvr_poly_compile cost more than the triangles of a short
 * run, and OT order switches textures every few prims; the compiled header
 * only depends on (texture address, format, blend). */
#define HDR_CACHE 128
typedef struct
{
    uint32_t       addr;    /* 0 = untextured */
    int            fmt, blend, filter, used;
    pvr_poly_hdr_t hdr;
} PvrHdrSlot;
static PvrHdrSlot s_hdrCache[HDR_CACHE];

static int s_spriteSampling;

static void Pvr_SendHeader(void)
{
    s_vtxBytes += 32;
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    uint32_t       addr = 0;
    int            fmt  = 0;
    int            filter = s_spriteSampling ? PVR_FILTER_NONE : PVR_FILTER_BILINEAR;
    PvrHdrSlot*    slot;

    if (s_bindPage)
    {
        if (s_bindPage->kind == KIND_PAL4)
            fmt = PVR_TXRFMT_PAL4BPP | PVR_TXRFMT_4BPP_PAL(s_bindPal->bank);
        else if (s_bindPage->kind == KIND_PAL8)
            fmt = PVR_TXRFMT_PAL8BPP | PVR_TXRFMT_8BPP_PAL(s_bindPal->bank);
        else
            fmt = PVR_TXRFMT_ARGB1555;
        addr = (uint32_t)s_bindPage->addr;
    }
    slot = &s_hdrCache[((addr >> 5) ^ (addr >> 13) ^ ((uint32_t)fmt >> 21) ^ (uint32_t)s_blend * 37u ^ (uint32_t)filter * 17u) & (HDR_CACHE - 1)];
    if (slot->used && slot->addr == addr && slot->fmt == fmt && slot->blend == s_blend && slot->filter == filter)
    {
        pvr_poly_hdr_t* d = (pvr_poly_hdr_t*)pvr_dr_target(s_dr);
        *d = slot->hdr;
        pvr_dr_commit(d);
        s_hdrDirty = 0;
        return;
    }

    if (s_bindPage)
    {
        pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, fmt | PVR_TXRFMT_TWIDDLED, 256, 256,
                         s_bindPage->addr, filter);
        cxt.txr.env = PVR_TXRENV_MODULATEALPHA;
    }
    else
        pvr_poly_cxt_col(&cxt, PVR_LIST_TR_POLY);

    /* Offset colour = ShVertex.spec, the fog colour gpu_xbox.c's ApplyFog
     * blends towards (it darkens col by the same factor). */
    cxt.gen.specular     = PVR_SPECULAR_ENABLE;
    cxt.gen.culling      = PVR_CULLING_NONE;
    cxt.gen.shading      = PVR_SHADE_GOURAUD;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write      = PVR_DEPTHWRITE_DISABLE;
    cxt.blend.src_enable = PVR_BLEND_DISABLE;
    cxt.blend.dst_enable = PVR_BLEND_DISABLE;
    switch (s_blend)
    {
        case 2:  /* ABR 1: B + F */
            cxt.blend.src = PVR_BLEND_ONE;
            cxt.blend.dst = PVR_BLEND_ONE;
            break;
        case 3:  /* ABR 2: B - F, approximated as B * (1 - F) */
            cxt.blend.src = PVR_BLEND_ZERO;
            cxt.blend.dst = PVR_BLEND_INVDESTCOLOR;   /* dst slot: "dest" = the source colour */
            break;
        case 4:  /* ABR 3: B + F/4 (vertex alpha forced to 1/4 below) */
            cxt.blend.src = PVR_BLEND_SRCALPHA;
            cxt.blend.dst = PVR_BLEND_ONE;
            break;
        default: /* opaque (texel alpha = PSX colour-0 cut-out) and ABR 0 */
            cxt.blend.src = PVR_BLEND_SRCALPHA;
            cxt.blend.dst = PVR_BLEND_INVSRCALPHA;
            break;
    }
    pvr_poly_compile(&hdr, &cxt);
    slot->addr  = addr;
    slot->fmt   = fmt;
    slot->blend = s_blend;
    slot->filter = filter;
    slot->used  = 1;
    slot->hdr   = hdr;
    {
        pvr_poly_hdr_t* d = (pvr_poly_hdr_t*)pvr_dr_target(s_dr);
        *d = hdr;
        pvr_dr_commit(d);
    }
    s_hdrDirty = 0;
}

/* gpu_xbox.c only produces colours in 0..1 (it clamps the PSX x2 texel
 * modulation at 255; fog factors are 0..1), so no clamp: four multiply +
 * truncate, no branches. (A float-colour TA vertex was tried and measured no
 * faster: 64-byte vertices cost in store-queue writes what they save here.) */
static inline uint32_t Pvr_Argb(const float* c, float alphaScale)
{
    uint32_t a = (uint32_t)(int)(c[3] * alphaScale * 255.0f + 0.5f);
    uint32_t r = (uint32_t)(int)(c[0] * 255.0f + 0.5f);
    uint32_t g = (uint32_t)(int)(c[1] * 255.0f + 0.5f);
    uint32_t b = (uint32_t)(int)(c[2] * 255.0f + 0.5f);
    return ((a & 0xFF) << 24) | ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
}

/* ABR 2 (B - F) is drawn as B * (1 - F): on the dark floors blood lands on,
 * subtraction drives green and blue to zero where the product only scales
 * them, so splatters came out a dull brown. Doubling F (clamped) brings the
 * product close to the subtraction over that range. */
#define SUB_GAIN 2.0f

static inline uint32_t Pvr_ArgbGain(const float* c, float gain)
{
    float    r = c[0] * gain, g = c[1] * gain, b = c[2] * gain;
    uint32_t a = (uint32_t)(int)(c[3] * 255.0f + 0.5f);
    r = r > 1.0f ? 1.0f : r;
    g = g > 1.0f ? 1.0f : g;
    b = b > 1.0f ? 1.0f : b;
    return ((a & 0xFF) << 24) | ((uint32_t)(int)(r * 255.0f + 0.5f) << 16) |
           ((uint32_t)(int)(g * 255.0f + 0.5f) << 8) | (uint32_t)(int)(b * 255.0f + 0.5f);
}

static void Pvr_Flush(void)
{
    int   i, k;
    float alphaScale = (s_blend == 4) ? 0.25f : 1.0f;
    int   sub = s_blend == 3;
    float su = s_uvScaleU, sv = s_uvScaleV;
    int   textured = s_bindPage != NULL;

    if (s_batchN == 0 || !s_inScene)
    {
        s_batchN = 0;
        return;
    }
    if (s_vtxBytes + 32u + (uint32_t)s_batchN * 32u > VTX_BUDGET)
    {
        for (i = 0; i < s_batchN; i += s_strip4[i] ? 4 : 3)
            s_trisDropped += s_strip4[i] ? 2 : 1;
        if (!s_vtxOverflows++)
            SH_DBG("[PVR] frame over the %u KB vertex budget: rest of the frame dropped",
                   (unsigned)(VTX_BUDGET / 1024));
        s_batchN = 0;
        return;
    }
    if (s_hdrDirty)
        Pvr_SendHeader();
    s_vtxBytes += (uint32_t)s_batchN * 32u;

    /* Flat-shaded prims repeat one colour on every vertex and the fog term is
     * usually zero: skip the float->int conversions in both cases. */
    uint32_t lastCol[4] = { 0xFFFFFFFFu, 0, 0, 0 }, lastArgb = 0;

    /* Triangles go as 3-vertex strips; quads (GpuNv2a_BatchAllocQuad) as one
     * 4-vertex strip, which is the PSX quad's own vertex order: 4 vertices
     * converted and sent instead of 6. */
    for (i = 0; i < s_batchN;)
    {
        const int n = s_strip4[i] ? 4 : 3;
        if (i + n > s_batchN)
            break;
        for (k = 0; k < n; k++)
        {
            const ShVertex* s  = &s_batch[i + k];
            pvr_vertex_t*   vx = pvr_dr_target(s_dr);
            vx->flags = (k == n - 1) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
            vx->x     = s->pos[0];
            vx->y     = s->pos[1];
            vx->z     = 1.0f;
            vx->u     = s->tex[0] * su;
            vx->v     = s->tex[1] * sv;
            if (textured)
            {
                const uint32_t* cw = (const uint32_t*)s->col;
                const uint32_t* sw = (const uint32_t*)s->spec;
                if (cw[0] != lastCol[0] || cw[1] != lastCol[1] || cw[2] != lastCol[2] || cw[3] != lastCol[3])
                {
                    lastCol[0] = cw[0]; lastCol[1] = cw[1]; lastCol[2] = cw[2]; lastCol[3] = cw[3];
                    lastArgb   = sub ? Pvr_ArgbGain(s->col, SUB_GAIN) : Pvr_Argb(s->col, alphaScale);
                }
                vx->argb  = lastArgb;
                vx->oargb = (sw[0] | sw[1] | sw[2]) ? Pvr_Argb(s->spec, 0.0f) : 0;
            }
            else
            {
                /* No offset colour without a texture: fold the fog term in. */
                float c[4] = { s->col[0] + s->spec[0], s->col[1] + s->spec[1],
                               s->col[2] + s->spec[2], s->col[3] };
                vx->argb  = sub ? Pvr_ArgbGain(c, SUB_GAIN) : Pvr_Argb(c, alphaScale);
                vx->oargb = 0;
            }
            pvr_dr_commit(vx);
        }
        s_trisFrame += (unsigned)(n - 2);
        i += n;
    }
    s_batchN = 0;
}

ShVertex* GpuNv2a_BatchAlloc(int count)
{
    ShVertex* p;
    int       i;

    if (!s_inScene || count <= 0 || count > BATCH_MAX)
    {
        s_trisDropped += (unsigned)(count / 3);
        return NULL;
    }
    if (s_batchN + count > BATCH_MAX || s_batchN >= BATCH_SOFT)
        Pvr_Flush();
    p = &s_batch[s_batchN];
    for (i = 0; i < count; i += 3)
        s_strip4[s_batchN + i] = 0;
    s_batchN += count;
    return p;
}

/* Room for one quad (v0 v1 v2 v3, PSX order), drawn as a single strip. */
ShVertex* GpuNv2a_BatchAllocQuad(void)
{
    ShVertex* p;

    if (!s_inScene)
    {
        s_trisDropped += 2;
        return NULL;
    }
    if (s_batchN + 4 > BATCH_MAX || s_batchN >= BATCH_SOFT)
        Pvr_Flush();
    p = &s_batch[s_batchN];
    s_strip4[s_batchN] = 1;
    s_batchN += 4;
    return p;
}

void GpuNv2a_EmitTris(const ShVertex* verts, int count)
{
    ShVertex* d = GpuNv2a_BatchAlloc(count);
    if (d)
        memcpy(d, verts, (size_t)count * sizeof(ShVertex));
}

void GpuNv2a_BindPaletted(const void* page, const void* palette)
{
    const PvrPage* pg = page;
    const PvrPal*  pl = palette;

    Pvr_Flush();
    if (pg && pl && pg->magic == PAGE_MAGIC && pl->magic == PAL_MAGIC)
    {
        s_bindPage = (PvrPage*)pg;
        s_bindPal  = (PvrPal*)pl;
    }
    else
        s_bindPage = NULL, s_bindPal = NULL;
    s_uvScaleU = s_uvScaleV = 1.0f;             /* gpu_xbox.c already scaled by 1/256 */
    s_hdrDirty = 1;
}

void GpuNv2a_BindTexture(const void* addr, int w, int h)
{
    const PvrPage* pg = addr;
    static int     s_foreign;

    Pvr_Flush();
    s_bindPal = NULL;
    if (pg && pg->magic == PAGE_MAGIC && pg->kind == KIND_ARGB)
    {
        s_bindPage = (PvrPage*)pg;
        s_uvScaleU = 1.0f / (float)(w > 0 ? w : 256);
        s_uvScaleV = 1.0f / (float)(h > 0 ? h : 256);
    }
    else
    {
        if (addr && !s_foreign++)
            SH_DBG("[PVR] BindTexture with a non-PVR texture (%p): drawn untextured", addr);
        s_bindPage = NULL;
    }
    s_hdrDirty = 1;
}

void GpuNv2a_BindWhite(void)
{
    Pvr_Flush();
    s_bindPage = NULL;
    s_bindPal  = NULL;
    s_hdrDirty = 1;
}

void GpuNv2a_SetBlendMode(int mode)
{
    if (mode == s_blend)
        return;
    Pvr_Flush();
    s_blend    = mode;
    s_hdrDirty = 1;
}

void GpuPvr_SetSpriteSampling(int enabled)
{
    if (enabled == s_spriteSampling)
        return;
    Pvr_Flush();
    s_spriteSampling = enabled;
    s_hdrDirty = 1;
}

/* The PVR's user clip works in 32x32 tiles; the PSX drawing area is per pixel.
 * Not applied yet: gpu_xbox.c already discards prims fully outside it. */
void GpuNv2a_SetScissor(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; }

void GpuNv2a_SetDepthWrite(int enable)         { (void)enable; }
void GpuNv2a_SetPaletteDmaVariant(int variant) { (void)variant; }
void GpuNv2a_SplitPool(int on)                 { (void)on; }
void GpuNv2a_DrainGpu(void)                    { }
void GpuNv2a_ImageAdjust(float b, float c)     { (void)b; (void)c; }

/* A fill is a prim like any other: in OT order, opaque, untextured. */
void GpuNv2a_ClearRect(int x, int y, int w, int h, unsigned int argb)
{
    ShVertex  q[6];
    ShVertex* d;
    float     r = ((argb >> 16) & 0xFF) / 255.0f;
    float     g = ((argb >> 8) & 0xFF) / 255.0f;
    float     b = (argb & 0xFF) / 255.0f;
    int       i;
    PvrPage*  savePage  = s_bindPage;
    PvrPal*   savePal   = s_bindPal;
    int       saveBlend = s_blend;

    if (!s_inScene || w <= 0 || h <= 0)
        return;
    GpuNv2a_BindWhite();
    GpuNv2a_SetBlendMode(0);
    memset(q, 0, sizeof(q));
    q[0].pos[0] = (float)x;       q[0].pos[1] = (float)y;
    q[1].pos[0] = (float)(x + w); q[1].pos[1] = (float)y;
    q[2].pos[0] = (float)x;       q[2].pos[1] = (float)(y + h);
    q[3] = q[1];
    q[4].pos[0] = (float)(x + w); q[4].pos[1] = (float)(y + h);
    q[5] = q[2];
    for (i = 0; i < 6; i++)
    {
        q[i].col[0] = r; q[i].col[1] = g; q[i].col[2] = b; q[i].col[3] = 1.0f;
    }
    d = GpuNv2a_BatchAlloc(6);
    if (d)
        memcpy(d, q, sizeof(q));
    Pvr_Flush();

    s_bindPage = savePage;
    s_bindPal  = savePal;
    s_blend    = saveBlend;
    s_hdrDirty = 1;
}

/* ------------------------------------------------------------- frames */

static void Dc_VblankHandler(uint32_t code, void* data)
{
    (void)code; (void)data;
    s_vblCount++;
}

void GpuNv2a_Init(void)
{
    pvr_init_params_t params = {
        /* Only the translucent list is used (see the header comment). */
        { PVR_BINSIZE_0, PVR_BINSIZE_0, PVR_BINSIZE_32, PVR_BINSIZE_0, PVR_BINSIZE_0 },
        PVR_VTX_BUF, /* vertex buffer per frame (double-buffered) */
        0,           /* no vertex DMA */
        0,           /* no FSAA */
        1,           /* translucent autosort OFF: submission (= OT) order */
        4,           /* extra OPBs against tile-bin overflow (full-screen fog layers) */
        0,
    };

    Pvr_InitSpread();
    Pvr_PalInit();
    memset(s_pages, 0, sizeof(s_pages));
    {
        int i;
        for (i = 0; i < PAGE_N; i++)
            s_pages[i].key = -1;
    }
    if (pvr_init(&params) != 0)
    {
        SH_DBG("[PVR] pvr_init FAILED");
        return;
    }
    pvr_set_pal_format(PVR_PAL_ARGB1555);
    pvr_set_bg_color(0.0f, 0.0f, 0.0f);
    vblank_handler_add(Dc_VblankHandler, NULL);
    s_inited = 1;
    SH_DBG("[PVR] up: TR presort list, PAL4/PAL8 texture pages, %u KB PVR VRAM free",
           (unsigned)(pvr_mem_available() / 1024));
}

static uint64_t s_waitReadyNs, s_waitVblNs;
volatile int    g_DcProfSlow;

void GpuNv2a_FrameBegin(void)
{
    if (!s_inited || s_inScene)
        return;
    {
        uint64_t t0 = ShDc_TimeNs();
        pvr_wait_ready();
        s_waitReadyNs += ShDc_TimeNs() - t0;
    }
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_TR_POLY);
    pvr_dr_init(&s_dr);
    s_inScene       = 1;
    s_idleThisFrame = 0;
    s_bindPage      = NULL;
    s_bindPal       = NULL;
    s_blend         = -1;
    s_spriteSampling = 0;
    s_hdrDirty      = 1;
    s_trisFrame     = 0;
    if (s_vtxBytes > s_vtxMax)
        s_vtxMax = s_vtxBytes;
    s_vtxBytes      = 0;
    s_blitThisFrame = 0;
}

#if defined(SH_DC_SHOW_FPS)
/* FPS=1 builds: frames really presented per second (held empty frames are
 * not presented), drawn top-left over everything. The text is rendered with
 * the KOS minifont into a 64x16 RGB565 texture once per second. */
#include <dc/minifont.h>
static void Pvr_FpsOverlay(void)
{
    static pvr_ptr_t tex;
    static uint16_t  img[64 * 16] __attribute__((aligned(32)));
    static uint64_t  s_t0;
    static unsigned  s_frames, s_last = 0xFFFFFFFFu;
    static const float xy[4][2] = { { 8, 8 }, { 72, 8 }, { 8, 24 }, { 72, 24 } };
    uint64_t         now = ShDc_TimeNs();
    pvr_poly_cxt_t   cxt;
    pvr_poly_hdr_t   hdr;
    int              i;

    s_frames++;
    if (!tex && !(tex = pvr_mem_malloc(sizeof(img))))
        return;
    if (s_t0 == 0)
        s_t0 = now;
    if (now - s_t0 >= 1000000000ULL || s_last == 0xFFFFFFFFu)
    {
        char buf[16];
        unsigned fps = s_last == 0xFFFFFFFFu ? 0 : (unsigned)((s_frames * 1000000000ULL) / (now - s_t0));
        s_last   = fps;
        s_t0     = now;
        s_frames = 0;
        memset(img, 0, sizeof(img));
        snprintf(buf, sizeof(buf), "FPS %u", fps);
        minifont_draw_str(img, 64, buf);
        sq_cpy((void*)tex, img, sizeof(img));
    }
    Pvr_Flush();
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, 64, 16, tex,
                     PVR_FILTER_NONE);
    cxt.gen.culling      = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write      = PVR_DEPTHWRITE_DISABLE;
    cxt.blend.src        = PVR_BLEND_ONE;
    cxt.blend.dst        = PVR_BLEND_ZERO;
    cxt.txr.env          = PVR_TXRENV_REPLACE;
    pvr_poly_compile(&hdr, &cxt);
    {
        pvr_poly_hdr_t* d = (pvr_poly_hdr_t*)pvr_dr_target(s_dr);
        *d = hdr;
        pvr_dr_commit(d);
    }
    for (i = 0; i < 4; i++)
    {
        pvr_vertex_t* vx = pvr_dr_target(s_dr);
        vx->flags = (i == 3) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        vx->x     = xy[i][0];
        vx->y     = xy[i][1];
        vx->z     = 1.0f;
        vx->u     = (i & 1) ? 1.0f : 0.0f;
        vx->v     = (i & 2) ? 1.0f : 0.0f;
        vx->argb  = 0xFFFFFFFFu;
        vx->oargb = 0;
        pvr_dr_commit(vx);
    }
    s_vtxBytes += 5 * 32;
    s_hdrDirty = 1;
}
#endif

void GpuNv2a_FrameEnd(void)
{
    static uint64_t s_lastNs;

    if (s_inScene)
        Pvr_Flush();
    if (s_inScene && s_trisFrame == 0 && !s_blitThisFrame)
    {
        /* Nothing reached the PVR this frame: a VSync that the PSX would have
         * spent re-showing the displayed buffer (menus, message boxes and door
         * fades call VSync more than once per drawn frame). Presenting here
         * would show only the clear colour -- a black flash. Keep the scene
         * open instead; the next drawn frame lands in it and the screen keeps
         * the last real image meanwhile. */
        s_heldEmpty++;
    }
    else if (s_inScene)
    {
#if defined(SH_DC_SHOW_FPS)
        Pvr_FpsOverlay();
#endif
        /* The frame's clear colour (PSX GsSortClear / DRAWENV isbg: the fog
         * colour outdoors), as the NV2A backend clears with. The PVR reads its
         * background plane when this scene's render starts. */
        extern unsigned int GpuXbox_GetClearColor(void);
        unsigned int bg = GpuXbox_GetClearColor();
        pvr_set_bg_color(((bg >> 16) & 0xFF) / 255.0f, ((bg >> 8) & 0xFF) / 255.0f,
                         (bg & 0xFF) / 255.0f);
        Pvr_Flush();
        pvr_dr_finish();
        pvr_list_finish();
        pvr_scene_finish();
        s_inScene = 0;
    }
    g_Nv2aFrameCount++;
    if ((g_Nv2aFrameCount % 300) == 0)
    {
        uint64_t now = ShDc_TimeNs();
        SH_DBG("[FRAME] %d frames, last 300 in %u ms | tris=%u dropped=%u uploads=%u misses=%u "
               "stale=%u evicts=%u palOverflow=%u palWrites=%u palRetires=%u pvrFree=%uKB heldEmpty=%u vtxMax=%uKB vtxOver=%u",
               g_Nv2aFrameCount, (unsigned)((now - s_lastNs) / 1000000ULL), s_trisFrame,
               s_trisDropped, s_uploads, s_misses, s_staleHits, s_evicts, s_palOverflow, s_palWrites,
               s_palRetires,
               (unsigned)(pvr_mem_available() / 1024), s_heldEmpty, (unsigned)(s_vtxMax / 1024),
               s_vtxOverflows);
        s_vtxMax = 0;
        if (s_lastNs != 0 && now - s_lastNs > 9500000000ULL)
            g_DcProfSlow = 1;
        s_lastNs = now;
        {
            pvr_stats_t st;
            pvr_get_stats(&st);
            SH_DBG("[FRAMEWAIT] per frame: pvr_wait_ready %u us, vblank wait %u us | pvr: frame %u ms, ta %u ms, render %u ms, vtx %u B",
                   (unsigned)(s_waitReadyNs / 300000ULL), (unsigned)(s_waitVblNs / 300000ULL),
                   (unsigned)(st.frame_last_time / 1000000ULL), (unsigned)(st.reg_last_time / 1000000ULL),
                   (unsigned)(st.rnd_last_time / 1000000ULL), (unsigned)st.vtx_buffer_used);
        }
        s_waitReadyNs = s_waitVblNs = 0;
    }
}

unsigned GpuNv2a_VblCounter(void) { return s_vblCount; }
/* Spins until the next vblank, draining the log to the console meanwhile in
 * pieces small enough (16 bytes, ~1.4 ms of SCIF) not to overrun it.
 * Sleeping instead (genwait, woken from the vblank IRQ) measured ~15 ms per
 * frame slower in Flycast: the woken thread waits for the next scheduler
 * tick (HZ=100). */
extern int ShDc_LogDrainStep(void);

void GpuNv2a_WaitVbl(void)
{
    unsigned start = s_vblCount;
    uint64_t t0    = ShDc_TimeNs();
    while (s_vblCount == start)
        ShDc_LogDrainStep();
    s_waitVblNs += ShDc_TimeNs() - t0;
}

int      GpuNv2a_Ms(void)         { return (int)(ShDc_TimeNs() / 1000000ULL); }

/* Freeze frame (doors, map, menus, item pickup): the game stops drawing the
 * world and expects the last frame to stay under its UI and fades. Capture
 * copies the front buffer (640x480 RGB565, 32-bit VRAM area) into a 1024x512
 * non-twiddled RGB565 texture; while frozen, every frame starts with it as a
 * full-screen quad. Without it those frames showed an empty background in
 * between the drawn ones: the flicker through every door and menu. */
#define FREEZE_TW 1024
#define FREEZE_TH 512
static pvr_ptr_t s_freezeTex;
static int       s_frozen;

int GpuNv2a_FreezeCapture(void)
{
    const uint16_t* src;
    uint16_t*       dst;
    uint32_t        off;
    uint64_t        t0;
    int             y;

    if (!s_inited)
        return 0;
    if (!s_freezeTex)
    {
        s_freezeTex = pvr_mem_malloc(FREEZE_TW * FREEZE_TH * 2);
        if (!s_freezeTex)
        {
            SH_DBG("[PVR] freeze: no VRAM for the capture texture");
            return 0;
        }
    }
    if (vid_mode->pm != PM_RGB565 || vid_mode->width != 640 || vid_mode->height != 480)
    {
        static int s_warned;
        if (!s_warned++)
            SH_DBG("[PVR] freeze: framebuffer is not 640x480 RGB565 (pm=%d %dx%d)",
                   (int)vid_mode->pm, (int)vid_mode->width, (int)vid_mode->height);
        return 0;
    }
    t0 = ShDc_TimeNs();
    pvr_wait_render_done();
    off = ((uint32_t)pvr_get_front_buffer() - PVR_RAM_BASE) >> 1; /* KOS returns (fb32 << 1) + PVR_RAM_BASE */
    /* Framebuffers live in the 32-bit (linear) area at 0xa5000000; textures
     * (s_freezeTex) in the 64-bit area at 0xa4000000. */
    src = (const uint16_t*)(PVR_RAM_BASE + off);
    dst = (uint16_t*)s_freezeTex;
    for (y = 0; y < 480; y++)
        memcpy(dst + y * FREEZE_TW, src + y * 640, 640 * 2);
    s_frozen = 1;
    SH_DBG("[FREEZE] capture fb=%08x in %d us", (unsigned)(uintptr_t)src,
           (int)((ShDc_TimeNs() - t0) / 1000ULL));
    return 1;
}

void GpuNv2a_FreezeBlit(void)
{
    static const float xy[4][2] = { { 0, 0 }, { 640, 0 }, { 0, 480 }, { 640, 480 } };
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    int            i;

    if (!s_frozen || !s_inScene)
        return;
    Pvr_Flush();
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED,
                     FREEZE_TW, FREEZE_TH, s_freezeTex, PVR_FILTER_NONE);
    cxt.gen.culling      = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write      = PVR_DEPTHWRITE_DISABLE;
    cxt.blend.src        = PVR_BLEND_ONE;
    cxt.blend.dst        = PVR_BLEND_ZERO;
    cxt.txr.env          = PVR_TXRENV_REPLACE;
    pvr_poly_compile(&hdr, &cxt);
    {
        pvr_poly_hdr_t* d = (pvr_poly_hdr_t*)pvr_dr_target(s_dr);
        *d = hdr;
        pvr_dr_commit(d);
    }
    s_vtxBytes += 5 * 32;
    for (i = 0; i < 4; i++)
    {
        pvr_vertex_t* vx = pvr_dr_target(s_dr);
        vx->flags = (i == 3) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        vx->x     = xy[i][0];
        vx->y     = xy[i][1];
        vx->z     = 1.0f;
        vx->u     = xy[i][0] / (float)FREEZE_TW;
        vx->v     = xy[i][1] / (float)FREEZE_TH;
        vx->argb  = 0xFFFFFFFFu;
        vx->oargb = 0;
        pvr_dr_commit(vx);
    }
    s_hdrDirty      = 1;
    s_blitThisFrame = 1;
}

void GpuNv2a_FreezeRelease(void) { s_frozen = 0; }

/* Movie frames (fmv_dc.c): RGB565 in two 512x256 non-twiddled textures, the
 * one being filled never the one the last scene used. Rows past the frame
 * stay black, and the full-screen quad maps the 4:3 screen onto them (the
 * texture repeats vertically), so the letterbox bars cover whatever the game
 * left under the movie, the freeze frame included. */
#define MOVIE_TW 512
#define MOVIE_TH 256
static pvr_ptr_t s_movieTex[2];
static int       s_movieCur, s_movieW, s_movieH;

int GpuNv2a_MovieUpload(const uint16_t* rgb565, int w, int h)
{
    int i, y;

    if (!s_inited || w > MOVIE_TW || h > MOVIE_TH || (w * 2) % 32)
        return 0;
    if (!s_movieTex[0])
    {
        for (i = 0; i < 2; i++)
        {
            s_movieTex[i] = pvr_mem_malloc(MOVIE_TW * MOVIE_TH * 2);
            if (!s_movieTex[i])
            {
                SH_DBG("[PVR] movie: no VRAM for the frame textures");
                return 0;
            }
            memset((void*)s_movieTex[i], 0, MOVIE_TW * MOVIE_TH * 2);
        }
    }
    s_movieCur ^= 1;
    for (y = 0; y < h; y++)
        sq_cpy((uint16_t*)s_movieTex[s_movieCur] + y * MOVIE_TW, rgb565 + y * w, (size_t)w * 2);
    s_movieW = w;
    s_movieH = h;
    return 1;
}

void GpuNv2a_MovieBlit(void)
{
    static const float xy[4][2] = { { 0, 0 }, { 640, 0 }, { 0, 480 }, { 640, 480 } };
    pvr_poly_cxt_t cxt;
    pvr_poly_hdr_t hdr;
    float          sx, sy, x0, y0;
    int            i;

    if (!s_inScene || !s_movieW)
        return;
    Pvr_Flush();
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED,
                     MOVIE_TW, MOVIE_TH, s_movieTex[s_movieCur], PVR_FILTER_BILINEAR);
    cxt.gen.culling      = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.depth.write      = PVR_DEPTHWRITE_DISABLE;
    cxt.blend.src        = PVR_BLEND_ONE;
    cxt.blend.dst        = PVR_BLEND_ZERO;
    cxt.txr.env          = PVR_TXRENV_REPLACE;
    cxt.txr.uv_clamp     = PVR_UVCLAMP_U;
    pvr_poly_compile(&hdr, &cxt);
    {
        pvr_poly_hdr_t* d = (pvr_poly_hdr_t*)pvr_dr_target(s_dr);
        *d = hdr;
        pvr_dr_commit(d);
    }
    /* Fit the width, centre vertically: 320x208 -> 640x416 at y 32. */
    sx = (float)s_movieW / 640.0f;
    sy = sx;
    x0 = 0.0f;
    y0 = (480.0f - (float)s_movieH / sy) * 0.5f;
    for (i = 0; i < 4; i++)
    {
        pvr_vertex_t* vx = pvr_dr_target(s_dr);
        vx->flags = (i == 3) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
        vx->x     = xy[i][0];
        vx->y     = xy[i][1];
        vx->z     = 1.0f;
        vx->u     = (xy[i][0] - x0) * sx / (float)MOVIE_TW;
        vx->v     = (xy[i][1] - y0) * sy / (float)MOVIE_TH;
        vx->argb  = 0xFFFFFFFFu;
        vx->oargb = 0;
        pvr_dr_commit(vx);
    }
    s_hdrDirty      = 1;
    s_blitThisFrame = 1;
}
const void* GpuNv2a_ReadbackSurface(int fromLastQueued, int* w, int* h, int* pitch)
{
    (void)fromLastQueued;
    if (w) *w = 0;
    if (h) *h = 0;
    if (pitch) *pitch = 0;
    return NULL;
}

/* gpu_xbox.c's [ZETA] depth probe (log_diag only) reads the NV2A zeta buffer
 * through pbkit. A zero address makes it skip; the PVR has no readable Z. */
unsigned int pb_depth_stencil_addr(void)  { return 0; }
unsigned int pb_depth_stencil_pitch(void) { return 0; }
int          pb_busy(void)                { return 0; }

void* GpuNv2a_AllocTexMem(int bytes) { (void)bytes; return NULL; }

/* Debug hang report (main_dc.c): the game thread is stuck and no longer
 * presents, so when no scene is open the monitor thread takes the PVR over
 * and shows `lines` full screen. Waits for the PVR with a timeout: if the PVR
 * itself is what hung, the framebuffer text main_dc.c also writes is all
 * there is. */
#include <dc/biosfont.h>
void GpuNv2a_HangOverlay(const char* const* lines, int n)
{
    static pvr_ptr_t tex;
    pvr_poly_cxt_t   cxt;
    pvr_poly_hdr_t   hdr;
    pvr_vertex_t     v;
    int              i, pass;

    if (!s_inited)
        return;
    if (!tex && !(tex = pvr_mem_malloc(1024 * 512 * 2)))
        return;
    memset((void*)tex, 0, 1024 * 512 * 2);
    for (i = 0; i < n && i < 30; i++)
        minifont_draw_str((uint16_t*)tex + i * 16 * 1024, 1024, lines[i]);
    /* An open scene holds the store-queue lock (pvr_dr_init) for the hung
     * game thread: touching the TA from here would block for good. The
     * framebuffer text main_dc.c wrote is what shows then. */
    if (s_inScene)
    {
        SH_DBG("[HANG] overlay skipped: the game thread holds an open scene");
        return;
    }
    pvr_poly_cxt_txr(&cxt, PVR_LIST_TR_POLY, PVR_TXRFMT_RGB565 | PVR_TXRFMT_NONTWIDDLED, 1024, 512, tex,
                     PVR_FILTER_NONE);
    cxt.gen.culling      = PVR_CULLING_NONE;
    cxt.depth.comparison = PVR_DEPTHCMP_ALWAYS;
    cxt.blend.src        = PVR_BLEND_ONE;
    cxt.blend.dst        = PVR_BLEND_ZERO;
    cxt.txr.env          = PVR_TXRENV_REPLACE;
    pvr_poly_compile(&hdr, &cxt);
    for (pass = 0; pass < 2; pass++)
    {
        static const float xy[4][2] = { { 0, 0 }, { 640, 0 }, { 0, 480 }, { 640, 480 } };
        int waited = 0;
        while (pvr_check_ready() < 0 && waited < 1000)
        {
            thd_sleep(5);
            waited += 5;
        }
        if (waited >= 1000)
        {
            SH_DBG("[HANG] overlay: PVR not ready after 1 s (pass %d)", pass);
            return;
        }
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_TR_POLY);
        pvr_prim(&hdr, sizeof(hdr));
        for (i = 0; i < 4; i++)
        {
            v.flags = (i == 3) ? PVR_CMD_VERTEX_EOL : PVR_CMD_VERTEX;
            v.x     = xy[i][0];
            v.y     = xy[i][1];
            v.z     = 1.0f;
            v.u     = xy[i][0] / 1024.0f;
            v.v     = xy[i][1] / 512.0f;
            v.argb  = 0xFFFFFFFFu;
            v.oargb = 0;
            pvr_prim(&v, sizeof(v));
        }
        pvr_list_finish();
        pvr_scene_finish();
    }
    SH_DBG("[HANG] overlay shown (%d lines)", n);
}
