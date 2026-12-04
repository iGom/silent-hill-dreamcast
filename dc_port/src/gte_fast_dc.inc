/* gte_fast_dc.inc - included by dc_gate.sh into its copy of PsyX_GTE.cpp,
 * just before GTE_operator; the original RotTransPers is renamed
 * GTE_RotTransPers_Ref.
 *
 * RTPS/RTPT were ~23% of a frame in the intro alley: every C2_FLAG |= in the
 * shared helpers is a store into gteRegs, which may alias the matrix and
 * vector halves, so GCC reloads them around each one. This is the same
 * arithmetic with the inputs, the FLAG bits and the outputs held in locals and
 * written back once. Bit-exact with the reference (registers, FLAG, m_mac0,
 * m_mac3); debug builds check that on live calls. PGXP and the whole-map far
 * projection keep the reference path. */

static inline __attribute__((always_inline)) int Dc_Rtp(int idx, int lm)
{
	const int       sf  = m_sf;
	const int       vx  = VX(idx), vy = VY(idx), vz = VZ(idx);
	const int       min = lm ? 0 : -0x8000;
	unsigned int    fl  = 0;
	long long       m1, m2, m3, a;
	int             mac1, mac2, mac3, ir1, ir2, ir3, sz, h, sx, sy, v12;
	unsigned int    q;

	m1 = ((long long)C2_TRX << 12) + (C2_R11 * vx) + (C2_R12 * vy) + (C2_R13 * vz);
	m2 = ((long long)C2_TRY << 12) + (C2_R21 * vx) + (C2_R22 * vy) + (C2_R23 * vz);
	m3 = ((long long)C2_TRZ << 12) + (C2_R31 * vx) + (C2_R32 * vy) + (C2_R33 * vz);

	if (m1 > 0x7ffffffffffLL)  fl |= (1u << 31) | (1 << 30);
	if (m1 < -0x8000000000LL)  fl |= (1u << 31) | (1 << 27);
	if (m2 > 0x7ffffffffffLL)  fl |= (1u << 31) | (1 << 29);
	if (m2 < -0x8000000000LL)  fl |= (1u << 31) | (1 << 26);
	if (m3 > 0x7ffffffffffLL)  fl |= (1u << 31) | (1 << 28);
	if (m3 < -0x8000000000LL)  fl |= (1u << 31) | (1 << 25);
	mac1 = (int)(sf ? m1 >> 12 : m1);
	mac2 = (int)(sf ? m2 >> 12 : m2);
	mac3 = (int)(sf ? m3 >> 12 : m3);

	ir1 = mac1;
	if (ir1 > 0x7fff)     { fl |= (1u << 31) | (1 << 24); ir1 = 0x7fff; }
	else if (ir1 < min)   { fl |= (1u << 31) | (1 << 24); ir1 = min; }
	ir2 = mac2;
	if (ir2 > 0x7fff)     { fl |= (1u << 31) | (1 << 23); ir2 = 0x7fff; }
	else if (ir2 < min)   { fl |= (1u << 31) | (1 << 23); ir2 = min; }
	v12 = (int)(m3 >> 12);
	if (v12 < -0x8000 || v12 > 0x7fff)
		fl |= (1 << 22);
	ir3 = mac3;
	if (ir3 > 0x7fff)     ir3 = 0x7fff;
	else if (ir3 < min)   ir3 = min;

	sz = v12;
	if (sz > 0xffff)      { fl |= (1u << 31) | (1 << 18); sz = 0xffff; }
	else if (sz < 0)      { fl |= (1u << 31) | (1 << 18); sz = 0; }

	q = gte_divide((unsigned short)C2_H, (unsigned short)sz);
	if (q == 0xffffffffu) { fl |= (1u << 31) | (1 << 17); h = 0x1ffff; }
	else                  h = (int)(q > 0x1ffff ? 0x1ffff : q);

	a = (long long)C2_OFX + ((long long)(short)ir1 * h);
	if (a > 0x7fffffffLL)   fl |= (1u << 31) | (1 << 16);
	if (a < -0x80000000LL)  fl |= (1u << 31) | (1 << 15);
	a >>= 16;
	if (a > 0x3ff)        { fl |= (1u << 31) | (1 << 14); sx = 0x3ff; }
	else if (a < -0x400)  { fl |= (1u << 31) | (1 << 14); sx = -0x400; }
	else                  sx = (int)a;

	a = (long long)C2_OFY + ((long long)(short)ir2 * h);
	m_mac0 = a;
	if (a > 0x7fffffffLL)   fl |= (1u << 31) | (1 << 16);
	if (a < -0x80000000LL)  fl |= (1u << 31) | (1 << 15);
	a >>= 16;
	if (a > 0x3ff)        { fl |= (1u << 31) | (1 << 13); sy = 0x3ff; }
	else if (a < -0x400)  { fl |= (1u << 31) | (1 << 13); sy = -0x400; }
	else                  sy = (int)a;

	m_mac3  = m3;
	C2_MAC1 = mac1;
	C2_MAC2 = mac2;
	C2_MAC3 = mac3;
	C2_IR1  = ir1;
	C2_IR2  = ir2;
	C2_IR3  = ir3;
	C2_SZ0  = C2_SZ1;
	C2_SZ1  = C2_SZ2;
	C2_SZ2  = C2_SZ3;
	C2_SZ3  = sz;
	C2_SXY0 = C2_SXY1;
	C2_SXY1 = C2_SXY2;
	C2_SX2  = sx;
	C2_SY2  = sy;
	C2_FLAG |= fl;
	return h;
}

#if defined(SH_DC_DEBUG)
#include <stdio.h>
#include <string.h>
extern "C" FILE* g_ShDebugLog;
#define DC_GTE_LOG(fmt, ...) do { if (g_ShDebugLog) fprintf(g_ShDebugLog, fmt "\n", ##__VA_ARGS__); } while (0)
static unsigned s_dcRtpChecked, s_dcRtpBad;

/* Runs both paths on the same input and compares everything they write. */
static int Dc_RtpChecked(int idx, int lm)
{
	GTERegisters in = gteRegs, ref;
	long long    in0 = m_mac0, in3 = m_mac3, ref0, ref3;
	int          hRef, hDc;

	hRef = GTE_RotTransPers_Ref(idx, lm);
	ref = gteRegs; ref0 = m_mac0; ref3 = m_mac3;
	gteRegs = in; m_mac0 = in0; m_mac3 = in3;
	hDc = Dc_Rtp(idx, lm);
	s_dcRtpChecked++;
	if (hDc != hRef || m_mac3 != ref3 || m_mac0 != ref0 || memcmp(&gteRegs, &ref, sizeof(ref)) != 0)
	{
		if (s_dcRtpBad++ < 8)
			DC_GTE_LOG("[GTE-DC] RTP MISMATCH #%u idx=%d lm=%d sf=%d h=%d/%d flag=%08x/%08x sxy=%08x/%08x sz=%u/%u",
			       s_dcRtpBad, idx, lm, m_sf, hDc, hRef, (unsigned)gteRegs.CP2C.p[31].d,
			       (unsigned)ref.CP2C.p[31].d, (unsigned)gteRegs.CP2D.p[14].d,
			       (unsigned)ref.CP2D.p[14].d, (unsigned)gteRegs.CP2D.p[19].w.l,
			       (unsigned)ref.CP2D.p[19].w.l);
		gteRegs = ref; m_mac0 = ref0; m_mac3 = ref3;
		return hRef;
	}
	if (s_dcRtpChecked == 200000)
		DC_GTE_LOG("[GTE-DC] RTP fast path checked on %u live calls, %u mismatches", s_dcRtpChecked, s_dcRtpBad);
	return hDc;
}
#endif

int GTE_RotTransPers(int idx, int lm)
{
	if (g_PsxWholeMapFar || g_PsxUsePgxp)
		return GTE_RotTransPers_Ref(idx, lm);
#if defined(SH_DC_DEBUG)
	if (s_dcRtpChecked < 200000)
		return Dc_RtpChecked(idx, lm);
#endif
	return Dc_Rtp(idx, lm);
}

/* GTE_operator is the original renamed (dc_gate.sh); debug builds count the
 * commands so the costly ones can be picked out of a profile. */
static int GTE_operator_Impl(int op);

/* RTPS/RTPT on the SH4 FPU (user chose speed over bit-exactness, 2026-11-30).
 * Even the exact path above still paid 9 64-bit multiplies, 64-bit shifts and
 * the UNR table walk (a software clz) per vertex. Here the matrix is turned to
 * float once per command and shared by RTPT's three vertices. Results can be
 * off by one unit where a value sits right on an integer boundary; floors are
 * kept as floors (not truncation) so negative coordinates do not drift. MAC
 * 44-bit overflow flags are not produced: they need |TR| near 2^31, and any
 * |TR| >= 2^23 (float can't hold it exactly) takes the exact path, as do
 * sf=0, PGXP and the whole-map far projection. */
#if !defined(SH_DC_GTE_EXACT)
#define DC_GTE_FPU 1

static inline __attribute__((always_inline)) float Dc_Rcp(float x)
{
	float r = x * x;
	__asm__("fsrra %0" : "+f"(r));
	return r;
}

/* floor() for x in [-lim, lim): ftrc truncates, the bias makes it positive. */
#define DC_FLOOR(x, bias) ((int)((x) + (float)(bias)) - (bias))

static inline __attribute__((always_inline)) int Dc_RtpF(int idx, int lm,
	float r11, float r12, float r13, float r21, float r22, float r23,
	float r31, float r32, float r33, float tx, float ty, float tz,
	float ofx, float ofy, float hf)
{
	const float     vx = (float)VX(idx), vy = (float)VY(idx), vz = (float)VZ(idx);
	const float     fmin = lm ? 0.0f : -32768.0f;
	unsigned int    fl = 0;
	float           f1, f2, f3, a;
	int             ir1, ir2, ir3, sz, h, sx, sy;

	f1 = tx + r11 * vx + r12 * vy + r13 * vz;
	f2 = ty + r21 * vx + r22 * vy + r23 * vz;
	f3 = tz + r31 * vx + r32 * vy + r33 * vz;

	if (f1 >= 32768.0f)  { fl |= (1u << 31) | (1 << 24); ir1 = 0x7fff; }
	else if (f1 < fmin)  { fl |= (1u << 31) | (1 << 24); ir1 = (int)fmin; }
	else                 ir1 = DC_FLOOR(f1, 32768);
	if (f2 >= 32768.0f)  { fl |= (1u << 31) | (1 << 23); ir2 = 0x7fff; }
	else if (f2 < fmin)  { fl |= (1u << 31) | (1 << 23); ir2 = (int)fmin; }
	else                 ir2 = DC_FLOOR(f2, 32768);
	if (f3 >= 32768.0f || f3 < -32768.0f)
		fl |= (1 << 22);
	if (f3 >= 32768.0f)  ir3 = 0x7fff;
	else if (f3 < fmin)  ir3 = (int)fmin;
	else                 ir3 = DC_FLOOR(f3, 32768);

	if (f3 >= 65536.0f)  { fl |= (1u << 31) | (1 << 18); sz = 0xffff; }
	else if (f3 < 0.0f)  { fl |= (1u << 31) | (1 << 18); sz = 0; }
	else                 sz = (int)f3;

	if ((unsigned)C2_H >= (unsigned)sz * 2)
	{
		fl |= (1u << 31) | (1 << 17);
		h = 0x1ffff;
	}
	else
	{
		h = (int)(hf * Dc_Rcp((float)sz) + 0.5f);
		if (h > 0x1ffff)
			h = 0x1ffff;
	}
	const float fh = (float)h;

	a = ofx + (float)ir1 * fh;
	if (a >= 2147483648.0f)       fl |= (1u << 31) | (1 << 16);
	else if (a < -2147483648.0f)  fl |= (1u << 31) | (1 << 15);
	a *= 1.0f / 65536.0f;
	if (a >= 1024.0f)        { fl |= (1u << 31) | (1 << 14); sx = 0x3ff; }
	else if (a < -1024.0f)   { fl |= (1u << 31) | (1 << 14); sx = -0x400; }
	else                     sx = DC_FLOOR(a, 2048);

	a = ofy + (float)ir2 * fh;
	if (a >= 2147483648.0f)       fl |= (1u << 31) | (1 << 16);
	else if (a < -2147483648.0f)  fl |= (1u << 31) | (1 << 15);
	a *= 1.0f / 65536.0f;
	if (a >= 1024.0f)        { fl |= (1u << 31) | (1 << 13); sy = 0x3ff; }
	else if (a < -1024.0f)   { fl |= (1u << 31) | (1 << 13); sy = -0x400; }
	else                     sy = DC_FLOOR(a, 2048);

	C2_MAC1 = (int)f1;
	C2_MAC2 = (int)f2;
	C2_MAC3 = (int)f3;
	m_mac3  = (long long)C2_MAC3 << 12;
	C2_IR1  = ir1;
	C2_IR2  = ir2;
	C2_IR3  = ir3;
	C2_SZ0  = C2_SZ1;
	C2_SZ1  = C2_SZ2;
	C2_SZ2  = C2_SZ3;
	C2_SZ3  = sz;
	C2_SXY0 = C2_SXY1;
	C2_SXY1 = C2_SXY2;
	C2_SX2  = sx;
	C2_SY2  = sy;
	C2_FLAG |= fl;
	return h;
}

/* Returns 0 when the exact path must run instead. */
static inline __attribute__((always_inline)) int Dc_RtpOpF(int op, int n)
{
	const int trx = C2_TRX, try_ = C2_TRY, trz = C2_TRZ;
	int       h = 0, v;

	if (!GTE_SF(gteop(op)) || g_PsxWholeMapFar || g_PsxUsePgxp)
		return 0;
	if ((unsigned)(trx + 0x800000) >= 0x1000000u || (unsigned)(try_ + 0x800000) >= 0x1000000u ||
	    (unsigned)(trz + 0x800000) >= 0x1000000u)
		return 0;

	const int   lm = GTE_LM(gteop(op));
	const float k = 1.0f / 4096.0f;
	const float r11 = C2_R11 * k, r12 = C2_R12 * k, r13 = C2_R13 * k;
	const float r21 = C2_R21 * k, r22 = C2_R22 * k, r23 = C2_R23 * k;
	const float r31 = C2_R31 * k, r32 = C2_R32 * k, r33 = C2_R33 * k;
	const float tx = (float)trx, ty = (float)try_, tz = (float)trz;
	const float ofx = (float)C2_OFX, ofy = (float)C2_OFY;
	const float hf = (float)(unsigned short)C2_H * 65536.0f;

	m_sf = 1;
	C2_FLAG = 0;
	for (v = 3 - n; v < 3; v++)
		h = Dc_RtpF(n == 1 ? 0 : v, lm, r11, r12, r13, r21, r22, r23, r31, r32, r33,
		            tx, ty, tz, ofx, ofy, hf);
	C2_MAC0 = int(F((long long)C2_DQB + ((long long)C2_DQA * h)));
	C2_IR0 = Lm_H(m_mac0, 1);
	return 1;
}

#if defined(SH_DC_DEBUG)
static unsigned s_dcFpuOps, s_dcFpuFlag, s_dcFpuDiff[4], s_dcFpuMax[4];

static inline void Dc_FpuNote(int k, int a, int b)
{
	unsigned d = (unsigned)(a > b ? a - b : b - a);
	if (d)
		s_dcFpuDiff[k]++;
	if (d > s_dcFpuMax[k])
		s_dcFpuMax[k] = d;
}

/* Inexact by design: measures how far the FPU path lands from the exact one
 * (screen x/y, SZ, IR0 and FLAG), then keeps the FPU result. */
static int Dc_RtpOpChecked(int op, int n)
{
	GTERegisters in = gteRegs, ref;
	long long    in0 = m_mac0, in3 = m_mac3;
	int          sfIn = m_sf, i;

	GTE_operator_Impl(op);
	ref = gteRegs;
	gteRegs = in; m_mac0 = in0; m_mac3 = in3; m_sf = sfIn;
	if (!Dc_RtpOpF(op, n))
	{
		gteRegs = ref;
		return 1;
	}
	for (i = 3 - n; i < 3; i++)
	{
		Dc_FpuNote(0, gteRegs.CP2D.p[12 + i].sw.l, ref.CP2D.p[12 + i].sw.l);
		Dc_FpuNote(1, gteRegs.CP2D.p[12 + i].sw.h, ref.CP2D.p[12 + i].sw.h);
		Dc_FpuNote(2, gteRegs.CP2D.p[17 + i].w.l, ref.CP2D.p[17 + i].w.l);
	}
	Dc_FpuNote(3, gteRegs.CP2D.p[8].sw.l, ref.CP2D.p[8].sw.l);
	if (gteRegs.CP2C.p[31].d != ref.CP2C.p[31].d)
		s_dcFpuFlag++;
	if (++s_dcFpuOps == 100000)
		DC_GTE_LOG("[GTE-FPU] %u ops: sx diff %u (max %u), sy diff %u (max %u), sz diff %u (max %u), ir0 diff %u (max %u), flag diff %u",
		           s_dcFpuOps, s_dcFpuDiff[0], s_dcFpuMax[0], s_dcFpuDiff[1], s_dcFpuMax[1],
		           s_dcFpuDiff[2], s_dcFpuMax[2], s_dcFpuDiff[3], s_dcFpuMax[3], s_dcFpuFlag);
	return 1;
}
#endif
#endif /* !SH_DC_GTE_EXACT */

/* MVMVA (0x12): 14-35% of the GTE commands in play. Same arithmetic as the
 * reference case 0x12, with the matrix, vector and translation read into
 * locals once, the FLAG bits gathered locally and every register written
 * back once (the reference's FLAG |= stores into gteRegs force GCC to reload
 * the matrix and vector around each term). Bit-exact, m_mac3 included;
 * debug builds compare live calls against the reference. */
#define DC_A44(m, fmax, fmin)                                       \
	do {                                                            \
		if ((m) > 0x7ffffffffffLL)  fl |= (fmax);                   \
		if ((m) < -0x8000000000LL)  fl |= (fmin);                   \
	} while (0)

static inline __attribute__((always_inline)) void Dc_Mvmva(int op)
{
	const int    o   = gteop(op);
	const int    sf  = GTE_SF(o), lm = GTE_LM(o);
	const int    mx  = GTE_MX(o), v = GTE_V(o), cv = GTE_CV(o);
	const int    vx  = VX(v), vy = VY(v), vz = VZ(v);
	const int    m11 = MX11(mx), m12 = MX12(mx), m13 = MX13(mx);
	const int    m21 = MX21(mx), m22 = MX22(mx), m23 = MX23(mx);
	const int    m31 = MX31(mx), m32 = MX32(mx), m33 = MX33(mx);
	const int    min = lm ? 0 : -0x8000;
	unsigned int fl  = 0;
	long long    a1, a2, a3;
	int          mac1, mac2, mac3, ir1, ir2, ir3;

	m_sf = sf;
	if (cv == 2)
	{
		/* The far-colour vector only feeds the first column, whose sum is
		 * checked and clamped but discarded (a PS1 GTE bug kept as is). */
		long long b1 = ((long long)CV1(cv) << 12) + (m11 * vx);
		long long b2 = ((long long)CV2(cv) << 12) + (m21 * vx);
		long long b3 = ((long long)CV3(cv) << 12) + (m31 * vx);
		int       t;
		a1 = (long long)(m12 * vy) + (m13 * vz);
		a2 = (long long)(m22 * vy) + (m23 * vz);
		a3 = (long long)(m32 * vy) + (m33 * vz);
		DC_A44(a1, (1u << 31) | (1 << 30), (1u << 31) | (1 << 27));
		DC_A44(a2, (1u << 31) | (1 << 29), (1u << 31) | (1 << 26));
		DC_A44(a3, (1u << 31) | (1 << 28), (1u << 31) | (1 << 25));
		DC_A44(b1, (1u << 31) | (1 << 30), (1u << 31) | (1 << 27));
		t = (int)(sf ? b1 >> 12 : b1);
		if (t > 0x7fff || t < -0x8000) fl |= (1u << 31) | (1 << 24);
		DC_A44(b2, (1u << 31) | (1 << 29), (1u << 31) | (1 << 26));
		t = (int)(sf ? b2 >> 12 : b2);
		if (t > 0x7fff || t < -0x8000) fl |= (1u << 31) | (1 << 23);
		DC_A44(b3, (1u << 31) | (1 << 28), (1u << 31) | (1 << 25));
		t = (int)(sf ? b3 >> 12 : b3);
		if (t > 0x7fff || t < -0x8000) fl |= (1 << 22);
		m_mac3 = b3;
	}
	else
	{
		a1 = ((long long)CV1(cv) << 12) + (m11 * vx) + (m12 * vy) + (m13 * vz);
		a2 = ((long long)CV2(cv) << 12) + (m21 * vx) + (m22 * vy) + (m23 * vz);
		a3 = ((long long)CV3(cv) << 12) + (m31 * vx) + (m32 * vy) + (m33 * vz);
		DC_A44(a1, (1u << 31) | (1 << 30), (1u << 31) | (1 << 27));
		DC_A44(a2, (1u << 31) | (1 << 29), (1u << 31) | (1 << 26));
		DC_A44(a3, (1u << 31) | (1 << 28), (1u << 31) | (1 << 25));
		m_mac3 = a3;
	}
	mac1 = (int)(sf ? a1 >> 12 : a1);
	mac2 = (int)(sf ? a2 >> 12 : a2);
	mac3 = (int)(sf ? a3 >> 12 : a3);
	ir1 = mac1;
	if (ir1 > 0x7fff)     { fl |= (1u << 31) | (1 << 24); ir1 = 0x7fff; }
	else if (ir1 < min)   { fl |= (1u << 31) | (1 << 24); ir1 = min; }
	ir2 = mac2;
	if (ir2 > 0x7fff)     { fl |= (1u << 31) | (1 << 23); ir2 = 0x7fff; }
	else if (ir2 < min)   { fl |= (1u << 31) | (1 << 23); ir2 = min; }
	ir3 = mac3;
	if (ir3 > 0x7fff)     { fl |= (1 << 22); ir3 = 0x7fff; }
	else if (ir3 < min)   { fl |= (1 << 22); ir3 = min; }
	C2_MAC1 = mac1;
	C2_MAC2 = mac2;
	C2_MAC3 = mac3;
	C2_IR1  = ir1;
	C2_IR2  = ir2;
	C2_IR3  = ir3;
	C2_FLAG = fl;
}
#undef DC_A44

#if defined(SH_DC_DEBUG)
static unsigned s_dcMvChecked, s_dcMvBad;

static int Dc_MvmvaChecked(int op)
{
	GTERegisters in = gteRegs, ref;
	long long    in0 = m_mac0, in3 = m_mac3, ref3;
	int          sfIn = m_sf, refSf;

	GTE_operator_Impl(op);
	ref = gteRegs; ref3 = m_mac3; refSf = m_sf;
	gteRegs = in; m_mac0 = in0; m_mac3 = in3; m_sf = sfIn;
	Dc_Mvmva(op);
	if (m_mac3 != ref3 || m_sf != refSf || memcmp(&gteRegs, &ref, sizeof(ref)) != 0)
	{
		if (s_dcMvBad++ < 8)
			DC_GTE_LOG("[GTE-DC] MVMVA MISMATCH #%u op=%08x flag=%08x/%08x mac1=%d/%d ir1=%d/%d",
			           s_dcMvBad, (unsigned)op, (unsigned)gteRegs.CP2C.p[31].d,
			           (unsigned)ref.CP2C.p[31].d, (int)gteRegs.CP2D.p[25].sd,
			           (int)ref.CP2D.p[25].sd, (int)gteRegs.CP2D.p[9].sd, (int)ref.CP2D.p[9].sd);
		gteRegs = ref; m_mac3 = ref3;
	}
	if (++s_dcMvChecked == 200000)
		DC_GTE_LOG("[GTE-DC] MVMVA fast path: %u live calls checked, %u mismatches",
		           s_dcMvChecked, s_dcMvBad);
	return 1;
}
#endif

#if defined(SH_DC_DEBUG)
static unsigned s_dcOpCount[64], s_dcOpTotal;
#endif

int GTE_operator(int op)
{
#if defined(SH_DC_DEBUG)
	s_dcOpCount[GTE_FUNCT(gteop(op))]++;
	if (++s_dcOpTotal == 3000000)
	{
		unsigned c[64];
		int      i, k;
		memcpy(c, s_dcOpCount, sizeof(c));
		for (k = 0; k < 8; k++)
		{
			int best = 0;
			for (i = 1; i < 64; i++)
				if (c[i] > c[best])
					best = i;
			if (!c[best])
				break;
			DC_GTE_LOG("[GTE-DC] op 0x%02x: %u of %u", best, c[best], s_dcOpTotal);
			c[best] = 0;
		}
	}
#endif
	if (GTE_FUNCT(gteop(op)) == 0x12)
	{
#if defined(SH_DC_DEBUG)
		if (s_dcMvChecked < 200000)
			return Dc_MvmvaChecked(op);
#endif
		Dc_Mvmva(op);
		return 1;
	}
#if defined(DC_GTE_FPU)
	{
		const int funct = GTE_FUNCT(gteop(op));
		if (funct <= 0x01 || funct == 0x30)
		{
#if defined(SH_DC_DEBUG)
			if (s_dcFpuOps < 100000)
				return Dc_RtpOpChecked(op, funct <= 0x01 ? 1 : 3);
#endif
			if (Dc_RtpOpF(op, funct <= 0x01 ? 1 : 3))
				return 1;
		}
	}
#endif
	return GTE_operator_Impl(op);
}
