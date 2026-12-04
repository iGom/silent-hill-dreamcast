/* Debug-build check that dc_port/include/inline_c.h's folded MFC2/MTC2/
 * CTC2/CFC2 leave gteRegs and return exactly what PsyCross's functions do,
 * for every register number as a compile-time constant. */
#if defined(SH_DC_DEBUG)
#include <string.h>
#include "inline_c.h"
#include "sh_log.h"

#define DC_GTE_ALL(X) \
    X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15) \
    X(16) X(17) X(18) X(19) X(20) X(21) X(22) X(23) X(24) X(25) X(26) X(27) X(28) X(29) X(30) X(31)

static unsigned int s_seed = 0x1234567u;
static unsigned int s_init[96];
static unsigned int s_ref[96];
static unsigned     s_bad;

static unsigned int Rnd(void)
{
    s_seed = s_seed * 1103515245u + 12345u;
    return (s_seed >> 16) | (s_seed << 16);
}

static void Fill(void)
{
    int i;
    for (i = 0; i < 96; i++)
        s_init[i] = Rnd();
    memcpy(Dc_GteWords, s_init, sizeof(s_init));
}

static void Check(const char* op, int reg, unsigned int a, unsigned int b)
{
    if (a != b || memcmp(Dc_GteWords, s_ref, sizeof(s_ref)) != 0)
    {
        if (s_bad++ < 8)
            SH_DBG("[GTE-DC] inline %s reg %d MISMATCH ret %08x/%08x", op, reg, a, b);
    }
}

#define T_MFC2(R) { unsigned int a, b; Fill(); b = (MFC2)(R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); a = MFC2(R); Check("MFC2", R, a, b); \
    Fill(); b = (unsigned int)(MFC2_S)(R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); a = (unsigned int)MFC2_S(R); Check("MFC2_S", R, a, b); }
#define T_MTC2(R) { unsigned int v = Rnd(); Fill(); (MTC2)(v, R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); MTC2(v, R); Check("MTC2", R, 0, 0); \
    Fill(); (MTC2_S)((int)v, R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); MTC2_S((int)v, R); Check("MTC2_S", R, 0, 0); }
#define T_CTC2(R) { unsigned int v = Rnd(); Fill(); (CTC2)(v, R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); CTC2(v, R); Check("CTC2", R, 0, 0); \
    Fill(); (CTC2_S)((int)v, R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); CTC2_S((int)v, R); Check("CTC2_S", R, 0, 0); }
#define T_CFC2(R) { unsigned int a, b; Fill(); b = (CFC2)(R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); a = CFC2(R); Check("CFC2", R, a, b); \
    Fill(); b = (unsigned int)(CFC2_S)(R); memcpy(s_ref, Dc_GteWords, sizeof(s_ref)); \
    memcpy(Dc_GteWords, s_init, sizeof(s_init)); a = (unsigned int)CFC2_S(R); Check("CFC2_S", R, a, b); }

void ShDc_GteInlineTest(void)
{
    unsigned int save[96];
    int          pass;

    memcpy(save, Dc_GteWords, sizeof(save));
    for (pass = 0; pass < 64; pass++)
    {
        DC_GTE_ALL(T_MFC2)
        DC_GTE_ALL(T_MTC2)
        DC_GTE_ALL(T_CTC2)
        DC_GTE_ALL(T_CFC2)
    }
    for (pass = 0; pass < 20000; pass++)
    {
        int a, b;
        Fill();
        if (pass & 1)
        {
            Dc_GteWords[32 + 12] = (Dc_GteWords[32 + 12] & 0x07ff07ffu);
            Dc_GteWords[32 + 13] = (Dc_GteWords[32 + 13] & 0x07ff07ffu);
        }
        memcpy(s_init, Dc_GteWords, sizeof(s_init));
        b = (doCOP2)(0x01400006);
        memcpy(s_ref, Dc_GteWords, sizeof(s_ref));
        memcpy(Dc_GteWords, s_init, sizeof(s_init));
        a = doCOP2(0x01400006);
        Check("NCLIP", 6, (unsigned)a, (unsigned)b);
    }
    memcpy(Dc_GteWords, save, sizeof(save));
    SH_DBG("[GTE-DC] inline MFC2/MTC2/CTC2/CFC2 (64 passes x 32 regs) + NCLIP (20000) vs PsyCross: %u mismatches", s_bad);
}
#else
void ShDc_GteInlineTest(void) { }
#endif
