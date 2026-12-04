/* inline_c.h (DC) - first on the game's include path; wraps PsyCross's.
 *
 * The gte_* macros move every GTE register through MTC2/MFC2/CTC2/CFC2, each
 * an out-of-line call with a switch on a register number that is a constant
 * at every macro site: ~9% of a frame in the intro alley. These inline copies
 * fold the switch at compile time to the same store or load the functions do
 * (including MFC2's write-back of the extended value). Registers with real
 * side effects (SXY FIFO push, IRGB/ORGB, LZCS, FLAG) and non-constant numbers
 * still call the PsyCross functions; the parenthesised names below bypass the
 * macros. */
#ifndef SH_DC_INLINE_C_H
#define SH_DC_INLINE_C_H

#include_next "inline_c.h"

/* gteRegs = { CP0[32], CP2D[32], CP2C[32] } as words, without gtereg.h. */
extern unsigned int Dc_GteWords[96] __asm__("_gteRegs");
#define DC_GTE_D(r) Dc_GteWords[32 + (r)]
#define DC_GTE_C(r) Dc_GteWords[64 + (r)]

static inline __attribute__((always_inline)) unsigned int Dc_MFC2(int reg)
{
	if (!__builtin_constant_p(reg))
		return (MFC2)(reg);
	switch (reg)
	{
	case 1: case 3: case 5: case 8: case 9: case 10: case 11:
		DC_GTE_D(reg) = (unsigned int)(int)(short)DC_GTE_D(reg);
		return DC_GTE_D(reg);
	case 7: case 16: case 17: case 18: case 19:
		DC_GTE_D(reg) = DC_GTE_D(reg) & 0xffffu;
		return DC_GTE_D(reg);
	case 15:
		DC_GTE_D(15) = DC_GTE_D(14);
		return DC_GTE_D(15);
	case 28: case 29:
		return (MFC2)(reg);
	default:
		return DC_GTE_D(reg);
	}
}

static inline __attribute__((always_inline)) int Dc_MFC2_S(int reg)
{
	if (!__builtin_constant_p(reg) || reg == 28 || reg == 29)
		return (MFC2_S)(reg);
	return (int)Dc_MFC2(reg);
}

static inline __attribute__((always_inline)) void Dc_MTC2(unsigned int value, int reg)
{
	if (!__builtin_constant_p(reg) || reg == 15 || reg == 28 || reg == 30 || reg == 31)
		(MTC2)(value, reg);
	else
		DC_GTE_D(reg) = value;
}

static inline __attribute__((always_inline)) void Dc_MTC2_S(int value, int reg)
{
	if (!__builtin_constant_p(reg) || reg == 15 || reg == 28 || reg == 30 || reg == 31)
		(MTC2_S)(value, reg);
	else
		DC_GTE_D(reg) = (unsigned int)value;
}

static inline __attribute__((always_inline)) void Dc_CTC2(unsigned int value, int reg)
{
	if (!__builtin_constant_p(reg) || reg == 31)
	{
		(CTC2)(value, reg);
		return;
	}
	switch (reg)
	{
	case 4: case 12: case 20: case 26: case 27: case 29: case 30:
		DC_GTE_C(reg) = (unsigned int)(int)(short)value;
		break;
	default:
		DC_GTE_C(reg) = value;
		break;
	}
}

static inline __attribute__((always_inline)) void Dc_CTC2_S(int value, int reg)
{
	if (!__builtin_constant_p(reg) || reg == 31)
		(CTC2_S)(value, reg);
	else
		Dc_CTC2((unsigned int)value, reg);
}

static inline __attribute__((always_inline)) unsigned int Dc_CFC2(int reg)   { return DC_GTE_C(reg); }
static inline __attribute__((always_inline)) int          Dc_CFC2_S(int reg) { return (int)DC_GTE_C(reg); }

/* NCLIP is half of all GTE commands the game issues (back-face test per
 * polygon) and the cheapest; run it here instead of through doCOP2 ->
 * GTE_operator -> switch. Same MAC0, and FLAG ends 0 as in PsyCross. The
 * internal m_mac0/m_sf it skips are rewritten by every command before use. */
static inline __attribute__((always_inline)) int Dc_doCOP2(int op)
{
	if (__builtin_constant_p(op) && op == 0x01400006)
	{
		unsigned int s0 = DC_GTE_D(12), s1 = DC_GTE_D(13), s2 = DC_GTE_D(14);
		int sx0 = (short)s0, sy0 = (short)(s0 >> 16);
		int sx1 = (short)s1, sy1 = (short)(s1 >> 16);
		int sx2 = (short)s2, sy2 = (short)(s2 >> 16);
		long long v = (long long)(sx0 * sy1) + (sx1 * sy2) + (sx2 * sy0) - (sx0 * sy2) - (sx1 * sy0) - (sx2 * sy1);
		DC_GTE_D(24) = (unsigned int)(int)v;
		DC_GTE_C(31) = 0;
		return 1;
	}
	return (doCOP2)(op);
}

#define doCOP2(op)         Dc_doCOP2(op)
#define MFC2(reg)          Dc_MFC2(reg)
#define MFC2_S(reg)        Dc_MFC2_S(reg)
#define MTC2(value, reg)   Dc_MTC2((value), (reg))
#define MTC2_S(value, reg) Dc_MTC2_S((value), (reg))
#define CTC2(value, reg)   Dc_CTC2((value), (reg))
#define CTC2_S(value, reg) Dc_CTC2_S((value), (reg))
#define CFC2(reg)          Dc_CFC2(reg)
#define CFC2_S(reg)        Dc_CFC2_S(reg)

#endif
