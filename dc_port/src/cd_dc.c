/*
 * cd_dc.c - sector reads of the original disc, from a sector pack on /cd.
 *
 * Minimal disc backend pulled ahead of step 4 so step 3 has something to draw:
 * dc_port/tools/mkdiscpack.py cooks the sectors of the chosen directories into
 * DISC.PAK (little-endian index that keeps the original LBAs), and the CDI
 * carries it next to the ELF. A sector the pack does not hold reads as zeros
 * and is logged once per run of misses. XA (Mode-2 Form-2) is not in the pack.
 */
#include <kos.h>
#include <stdint.h>
#include <string.h>

#include "sh_log.h"

#define PACK_PATH   "/cd/DISC.PAK"
#define PACK_MAGIC  0x4B504853u /* "SHPK" */
#define SECTOR_SIZE 2048

typedef struct {
    uint32_t magic, version, runCount, sectorSize, dataOffset, reserved;
} PackHeader;

typedef struct {
    uint32_t startLba, count, sectorIndex;
} PackRun;

static file_t   s_fd = FILEHND_INVALID;
static PackRun* s_runs;
static uint32_t s_runCount;
static uint32_t s_dataOffset;

int Cd_DcInit(void)
{
    PackHeader h;

    s_fd = fs_open(PACK_PATH, O_RDONLY);
    if (s_fd == FILEHND_INVALID)
    {
        SH_DBG("[CD] %s not found: every read returns zeros", PACK_PATH);
        return 0;
    }
    if (fs_read(s_fd, &h, sizeof(h)) != (ssize_t)sizeof(h) || h.magic != PACK_MAGIC ||
        h.sectorSize != SECTOR_SIZE || h.runCount == 0 || h.runCount > 4096)
    {
        SH_DBG("[CD] %s: bad header (magic %08lx)", PACK_PATH, (unsigned long)h.magic);
        fs_close(s_fd);
        s_fd = FILEHND_INVALID;
        return 0;
    }
    s_runs = malloc(h.runCount * sizeof(PackRun));
    if (!s_runs ||
        fs_read(s_fd, s_runs, h.runCount * sizeof(PackRun)) != (ssize_t)(h.runCount * sizeof(PackRun)))
    {
        SH_DBG("[CD] %s: cannot read %lu runs", PACK_PATH, (unsigned long)h.runCount);
        fs_close(s_fd);
        s_fd = FILEHND_INVALID;
        return 0;
    }
    s_runCount   = h.runCount;
    s_dataOffset = h.dataOffset;
    if (s_dataOffset % SECTOR_SIZE)
        SH_DBG("[CD] %s: data at %lu is not sector-aligned: every read is per-sector "
               "(rebuild it with dc_port/tools/mkdiscpack.py)", PACK_PATH, (unsigned long)s_dataOffset);
    SH_DBG("[CD] %s: %lu runs, %lu sectors", PACK_PATH, (unsigned long)s_runCount,
           (unsigned long)(s_runs[s_runCount - 1].sectorIndex + s_runs[s_runCount - 1].count));
    return 1;
}

static const PackRun* Cd_FindRun(uint32_t lba)
{
    uint32_t lo = 0, hi = s_runCount;

    while (lo < hi)
    {
        uint32_t mid = (lo + hi) / 2;
        if (lba < s_runs[mid].startLba)
            hi = mid;
        else if (lba >= s_runs[mid].startLba + s_runs[mid].count)
            lo = mid + 1;
        else
            return &s_runs[mid];
    }
    return NULL;
}

/* KOS iso9660 reads by DMA, many sectors per GD-ROM command, only into a
 * 32-byte-aligned buffer; anything else goes one sector per command. Game
 * destinations are arbitrary offsets in the emulated PSX RAM, so unaligned
 * ones are read in large aligned bursts here and copied. */
#define BOUNCE_SECTORS 32
static uint8_t s_bounce[BOUNCE_SECTORS * SECTOR_SIZE] __attribute__((aligned(32)));

static int Cd_ReadSectors(uint8_t* dst, int n)
{
    if (((uintptr_t)dst & 31) == 0)
        return fs_read(s_fd, dst, (size_t)n * SECTOR_SIZE) == (ssize_t)n * SECTOR_SIZE;
    while (n > 0)
    {
        int k = n < BOUNCE_SECTORS ? n : BOUNCE_SECTORS;
        if (fs_read(s_fd, s_bounce, (size_t)k * SECTOR_SIZE) != (ssize_t)k * SECTOR_SIZE)
            return 0;
        memcpy(dst, s_bounce, (size_t)k * SECTOR_SIZE);
        dst += (size_t)k * SECTOR_SIZE;
        n   -= k;
    }
    return 1;
}

/* Reads `count` 2048-byte sectors from absolute LBA `lba` into buf. Returns the
 * number of sectors that came from the pack (the rest are zero-filled). */
int ShDc_DiscRead(int lba, int count, void* buf)
{
    static int s_lastMissLba = -2;
    uint8_t*   dst = buf;
    int        got = 0;

    while (count > 0)
    {
        const PackRun* r = s_fd != FILEHND_INVALID ? Cd_FindRun((uint32_t)lba) : NULL;
        int            n = 1;

        if (r)
        {
            uint32_t inRun = r->startLba + r->count - (uint32_t)lba;
            n = count < (int)inRun ? count : (int)inRun;
            fs_seek(s_fd, s_dataOffset + (r->sectorIndex + (uint32_t)lba - r->startLba) * SECTOR_SIZE,
                    SEEK_SET);
            if (Cd_ReadSectors(dst, n))
                got += n;
            else
                memset(dst, 0, (size_t)n * SECTOR_SIZE);
        }
        else
        {
            if (lba != s_lastMissLba + 1)
                SH_DBG("[CD] LBA %d not in %s: zeros", lba, PACK_PATH);
            s_lastMissLba = lba;
            memset(dst, 0, SECTOR_SIZE);
        }
        lba   += n;
        count -= n;
        dst   += (size_t)n * SECTOR_SIZE;
    }
    return got;
}
