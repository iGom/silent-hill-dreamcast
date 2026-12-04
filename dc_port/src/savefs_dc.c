/*
 * savefs_dc.c - the memory card, kept on the VMU.
 *
 * mcard_xbox.c emulates a PSX memory card as one 128 KB image file. A VMU has
 * ~100 KB free, so the image itself lives on KOS's ramdisk (/ram/0.MCD) while
 * the game runs, and the VMU holds a compact copy: the directory block plus
 * only the PSX blocks the directory marks in use (a save is a few 8 KB
 * blocks). At boot that copy is expanded back into /ram/0.MCD; after the game
 * writes the card, the monitor thread (main_dc.c) writes it back once the
 * writes have settled.
 *
 * Only channel 0 (port A, first card slot) exists on the DC; mcard_xbox.c
 * reports every other channel as not connected.
 */
#include <kos.h>
#include <dc/vmu_pkg.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>

#include "sh_log.h"

#define CARD_PATH   "/ram/0.MCD"
#define VMU_PATH    "/vmu/a1/SHSAVE"
#define MC_BLOCK    8192
#define MC_BLOCKS   16
#define MC_FRAME    128
#define MC_TOTAL    (MC_BLOCK * MC_BLOCKS)
#define PACK_MAGIC  0x31434D53u      /* "SMC1" */
#define SETTLE_MS   1000

static uint8_t           s_card[MC_TOTAL];
static volatile int      s_dirty;
static volatile uint64_t s_lastWriteMs;

int XboxFs_ResolveSaveDir(char* out, int outSize)
{
    if (!out || outSize <= 0)
        return 0;
    snprintf(out, (size_t)outSize, "/ram");
    SH_DBG("[MCRD] card image: %s (copied to %s after each save)", CARD_PATH, VMU_PATH);
    return 1;
}

/* Directory frame i (1..15) of block 0 describes block i; 0x5x = in use. */
static uint16_t Card_UsedMask(const uint8_t* card)
{
    uint16_t mask = 1;
    int      i;
    for (i = 1; i < MC_BLOCKS; i++)
        if ((card[i * MC_FRAME] & 0xF0) == 0x50)
            mask |= (uint16_t)(1u << i);
    return mask;
}

/* Restores /ram/0.MCD from the VMU before mcard_xbox.c looks at it. */
void McardDc_Load(void)
{
    file_t   fd;
    uint32_t hdr[2];
    int      i, n = 0;
    FILE*    f;

    fd = fs_open(VMU_PATH, O_RDONLY);
    if (fd == FILEHND_INVALID)
    {
        SH_DBG("[MCRD] no %s: the game will format a fresh card", VMU_PATH);
        return;
    }
    if (fs_read(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr) || hdr[0] != PACK_MAGIC)
    {
        SH_DBG("[MCRD] %s is not a card pack: ignored", VMU_PATH);
        fs_close(fd);
        return;
    }
    memset(s_card + MC_BLOCK, 0xFF, MC_TOTAL - MC_BLOCK);
    for (i = 0; i < MC_BLOCKS; i++)
    {
        if (!(hdr[1] & (1u << i)))
            continue;
        if (fs_read(fd, s_card + i * MC_BLOCK, MC_BLOCK) != MC_BLOCK)
        {
            SH_DBG("[MCRD] %s truncated at block %d: ignored", VMU_PATH, i);
            fs_close(fd);
            return;
        }
        n++;
    }
    fs_close(fd);

    f = fopen(CARD_PATH, "wb");
    if (!f || fwrite(s_card, 1, MC_TOTAL, f) != MC_TOTAL)
    {
        SH_DBG("[MCRD] could not restore %s", CARD_PATH);
        if (f)
            fclose(f);
        return;
    }
    fclose(f);
    SH_DBG("[MCRD] card restored from %s (%d blocks)", VMU_PATH, n);
}

/* mcard_xbox.c, after every successful write to a card image. */
void McardDc_Written(int chan)
{
    if (chan != 0)
        return;
    s_lastWriteMs = timer_ms_gettime64();
    s_dirty       = 1;
}

/* A simple original icon: a pale disc (moon) over a dark grey field. */
static void Card_Icon(vmu_pkg_t* pkg, uint8_t* icon)
{
    int x, y;
    pkg->icon_pal[0] = 0xF333;
    pkg->icon_pal[1] = 0xF999;
    pkg->icon_pal[2] = 0xFEEE;
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++)
        {
            int dx = x - 16, dy = y - 13, d = dx * dx + dy * dy, c;
            c = d < 49 ? 2 : d < 81 ? 1 : 0;
            if (y > 24)
                c = 1;
            if (x & 1)
                icon[(y * 32 + x) / 2] |= (uint8_t)c;
            else
                icon[(y * 32 + x) / 2] = (uint8_t)(c << 4);
        }
}

static int Card_WriteVmu(void)
{
    static uint8_t packed[8 + MC_TOTAL];
    uint8_t        icon[512];
    vmu_pkg_t      pkg;
    uint8_t*       out = NULL;
    int            outLen = 0, len, i;
    uint16_t       mask;
    FILE*          f;
    file_t         fd;
    ssize_t        w;

    f = fopen(CARD_PATH, "rb");
    if (!f)
        return 0;
    len = (int)fread(s_card, 1, MC_TOTAL, f);
    fclose(f);
    if (len != MC_TOTAL)
        return 0;

    mask = Card_UsedMask(s_card);
    ((uint32_t*)packed)[0] = PACK_MAGIC;
    ((uint32_t*)packed)[1] = mask;
    len = 8;
    for (i = 0; i < MC_BLOCKS; i++)
        if (mask & (1u << i))
        {
            memcpy(packed + len, s_card + i * MC_BLOCK, MC_BLOCK);
            len += MC_BLOCK;
        }

    memset(&pkg, 0, sizeof(pkg));
    memset(icon, 0, sizeof(icon));
    strcpy(pkg.desc_short, "SILENT HILL");
    strcpy(pkg.desc_long, "Silent Hill DC port - saves");
    strcpy(pkg.app_id, "SH-DC-PORT");
    pkg.icon_cnt        = 1;
    pkg.icon_anim_speed = 0;
    pkg.eyecatch_type   = VMUPKG_EC_NONE;
    pkg.data_len        = len;
    pkg.data            = packed;
    pkg.icon_data       = icon;
    Card_Icon(&pkg, icon);
    if (vmu_pkg_build(&pkg, &out, &outLen) < 0)
        return 0;

    fd = fs_open(VMU_PATH, O_WRONLY | O_CREAT | O_TRUNC | O_META);
    if (fd == FILEHND_INVALID)
    {
        free(out);
        return 0;
    }
    w = fs_write(fd, out, (size_t)outLen);
    fs_close(fd);
    free(out);
    SH_DBG("[MCRD] card saved to %s: %d blocks, %d bytes%s", VMU_PATH,
           __builtin_popcount(mask), outLen, w == outLen ? "" : " (WRITE FAILED)");
    return w == outLen;
}

/* Monitor thread: write the VMU copy once the game has stopped writing. */
void McardDc_Poll(void)
{
    if (s_dirty && timer_ms_gettime64() - s_lastWriteMs >= SETTLE_MS)
    {
        s_dirty = 0;
        if (!Card_WriteVmu())
            SH_DBG("[MCRD] could not write %s (no VMU in port A, or full)", VMU_PATH);
    }
}
