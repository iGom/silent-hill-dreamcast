/*
 * mdec_dc.c - STR/MDEC frame decoder for the Dreamcast movie player.
 *
 * Same bitstream rules as pc_port's mdec.c (whose VLC table and quant
 * matrices are used: it is included here, public names renamed so the copy
 * the gate also builds does not clash), restructured for the SH4, where that
 * decoder took ~60 ms a frame against a 66 ms budget:
 *   - the bit reader takes the little-endian halfwords as they are, 16 bits
 *     per refill, instead of a byte-swapped copy read a byte at a time with
 *     64-bit shifts;
 *   - coefficients land as floats already scaled for an AAN IDCT (the same
 *     orthonormal transform as mdec.c's integer one, which needs 64-bit
 *     multiplies the SH4 lacks), and columns with no AC term skip their pass;
 *   - colour conversion is fixed point, one chroma sample per 2x2 pixels,
 *     straight to RGB565, the movie texture format.
 * Output differs from mdec.c by rounding only (at most one RGB565 step).
 */
#define mdec_init         MdecRef_Init
#define mdec_decode_frame MdecRef_DecodeFrame
#include "../../pc_port/src/fmv/mdec.c"
#undef mdec_init
#undef mdec_decode_frame

static float s_pre[64];             /* AAN input scale a[u] * a[v] / 8, natural order */
static float s_preZ[64];            /* the same, indexed by zigzag position */
static uint8_t s_r5[256], s_g6[256];
static int   s_ready;

static void Dc_Init(void)
{
    static const float a[8] = { 1.0f,         1.387039845f, 1.306562965f, 1.175875602f,
                                1.0f,         0.785694958f, 0.541196100f, 0.275899379f };
    int i;
    build_vlc_lut();
    for (i = 0; i < 64; i++)
        s_pre[i] = a[i >> 3] * a[i & 7] * 0.125f;
    for (i = 0; i < 64; i++)
        s_preZ[i] = s_pre[s_zigzag[i]];
    for (i = 0; i < 256; i++)
    {
        s_r5[i] = (uint8_t)(i >> 3);
        s_g6[i] = (uint8_t)(i >> 2);
    }
    s_ready = 1;
}

/* ------------------------------------------------------------ bits */

typedef struct
{
    const uint16_t* p;
    const uint16_t* end;
    uint32_t        buf;            /* next bits, MSB first */
    int             cnt;            /* valid bits in buf */
} DcBits;

static inline void Bits_Fill(DcBits* b)
{
    if (b->cnt <= 16)
    {
        uint32_t hw = b->p < b->end ? *b->p++ : 0;
        b->buf |= hw << (16 - b->cnt);
        b->cnt += 16;
    }
}

/* n = 1..16 */
static inline uint32_t Bits_Get(DcBits* b, int n)
{
    uint32_t v;
    Bits_Fill(b);
    v = b->buf >> (32 - n);
    b->buf <<= n;
    b->cnt -= n;
    return v;
}

static inline int32_t Bits_GetS(DcBits* b, int n)
{
    return (int32_t)(Bits_Get(b, n) << (32 - n)) >> (32 - n);
}

/* ----------------------------------------------------------- block */

/* One block into f (natural order, prescaled, zeroed by the caller). Returns
 * a mask of the columns holding a coefficient below row 0, or -1 when the
 * block had no AC term at all; mdec.c's rules: DC = 2 * s10, escapes are
 * run6 + s10 rounded to odd, every level clamped to 11 bits, a run past 63
 * or an invalid code ends the block. */
static int Dc_Block(DcBits* b, float* f, int qscale)
{
    int coef = 0, rows = 0, any = 0;

    f[0] = (float)(2 * Bits_GetS(b, 10)) * s_pre[0];
    for (;;)
    {
        vlc_lut_entry_t e;
        int             level, dq, j;

        Bits_Fill(b);
        e = s_vlc_lut[b->buf >> 16];
        if (e.flags & 0x80)
            break;
        b->buf <<= e.bits;
        b->cnt -= e.bits;
        if (e.flags & 0x02)
            break;
        if (e.flags & 0x01)
        {
            int aq;
            coef += (int)Bits_Get(b, 6) + 1;
            level = Bits_GetS(b, 10);
            if (coef > 63)
                break;
            j  = s_zigzag[coef];
            aq = ((level < 0 ? -level : level) * qscale * (int)s_intra_matrix[j]) >> 3;
            aq = (aq - 1) | 1;
            dq = level < 0 ? -aq : aq;
        }
        else
        {
            coef += e.run + 1;
            level = Bits_Get(b, 1) ? -e.level : e.level;
            if (coef > 63)
                break;
            j  = s_zigzag[coef];
            dq = (level * qscale * (int)s_intra_matrix[j]) >> 3;
        }
        dq = dq < -1024 ? -1024 : dq > 1023 ? 1023 : dq;
        f[j] = (float)dq * s_preZ[coef];
        any = 1;
        if (j >= 8)
            rows |= 1 << (j & 7);
    }
    return any ? rows : -1;
}

/* ------------------------------------------------------------ IDCT */

/* 8-point AAN (Arai-Agui-Nakajima) inverse DCT on p[0], p[s], ... p[7s]. */
#define AAN_1D(p, s)                                                                  \
    do {                                                                              \
        float t0 = p[0], t1 = p[2 * s], t2 = p[4 * s], t3 = p[6 * s];                 \
        float t10 = t0 + t2, t11 = t0 - t2, t13 = t1 + t3;                            \
        float t12 = (t1 - t3) * 1.414213562f - t13;                                   \
        float e0 = t10 + t13, e3 = t10 - t13, e1 = t11 + t12, e2 = t11 - t12;         \
        float z13 = p[5 * s] + p[3 * s], z10 = p[5 * s] - p[3 * s];                   \
        float z11 = p[s] + p[7 * s], z12 = p[s] - p[7 * s];                           \
        float o7 = z11 + z13, o11 = (z11 - z13) * 1.414213562f;                       \
        float z5 = (z10 + z12) * 1.847759065f;                                        \
        float o10 = 1.082392200f * z12 - z5, o12 = -2.613125930f * z10 + z5;          \
        float o6 = o12 - o7, o5 = o11 - o6, o4 = o10 + o5;                            \
        p[0] = e0 + o7; p[7 * s] = e0 - o7;                                           \
        p[s] = e1 + o6; p[6 * s] = e1 - o6;                                           \
        p[2 * s] = e2 + o5; p[5 * s] = e2 - o5;                                       \
        p[4 * s] = e3 + o4; p[3 * s] = e3 - o4;                                       \
    } while (0)

static inline int Dc_Round(float s)
{
    int v = (int)(s + (s >= 0.0f ? 0.5f : -0.5f));
    return v < -128 ? -128 : v > 127 ? 127 : v;
}

/* f (prescaled coefficients) -> out (-128..127). cols from Dc_Block. */
static void Dc_Idct(float* f, int cols, int16_t* out)
{
    int i;

    if (cols < 0)
    {
        /* DC only (most blocks of a dark scene): every output is DC / 8. */
        int16_t v = (int16_t)Dc_Round(f[0]);
        for (i = 0; i < 64; i++)
            out[i] = v;
        return;
    }
    for (i = 0; i < 8; i++)
    {
        if (cols & (1 << i))
        {
            float* c = &f[i];
            AAN_1D(c, 8);
        }
        else if (f[i] != 0.0f)
        {
            float v = f[i];
            f[8 + i] = f[16 + i] = f[24 + i] = f[32 + i] = f[40 + i] = f[48 + i] = f[56 + i] = v;
        }
    }
    for (i = 0; i < 8; i++)
    {
        float* r = &f[i * 8];
        AAN_1D(r, 1);
    }
    for (i = 0; i < 64; i++)
        out[i] = (int16_t)Dc_Round(f[i]);
}

/* ---------------------------------------------------------- colour */

#define PIX565(l)                                                                     \
    (uint16_t)((s_r5[Clamp255((l) + r0)] << 11) | (s_g6[Clamp255((l) + g0)] << 5) |   \
               s_r5[Clamp255((l) + b0)])

static inline int Clamp255(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* One 16x16 macroblock (Y0..Y3, then Cb, Cr at 8x8) to RGB565 at dst/stride.
 * Constants are mdec.c's 1.402 / 0.3437 / 0.7143 / 1.772 in 10-bit fixed
 * point; the +128 bias is folded in. */
static void Dc_Mb565(const int16_t blocks[6][64], uint16_t* dst, int stride)
{
    int cx, cy;
    for (cy = 0; cy < 8; cy++)
        for (cx = 0; cx < 8; cx++)
        {
            int            cr = blocks[5][cy * 8 + cx], cb = blocks[4][cy * 8 + cx];
            int            r0 = ((1436 * cr) >> 10) + 128;
            int            g0 = ((-352 * cb - 731 * cr) >> 10) + 128;
            int            b0 = ((1815 * cb) >> 10) + 128;
            const int16_t* Y  = blocks[(cy >> 2) * 2 + (cx >> 2)] + (cy & 3) * 16 + (cx & 3) * 2;
            uint16_t*      o  = dst + cy * 2 * stride + cx * 2;
            o[0]          = PIX565(Y[0]);
            o[1]          = PIX565(Y[1]);
            o[stride]     = PIX565(Y[8]);
            o[stride + 1] = PIX565(Y[9]);
        }
}

/* ----------------------------------------------------------- frame */

/* Decodes one frame (w, h multiples of 16) into out (RGB565, stride w).
 * bytes: the frame bitstream as stored on disc (little-endian halfwords).
 * Returns the macroblocks decoded, -1 on a bad stream. */
int MdecDc_Decode565(const uint8_t* bytes, size_t n, int w, int h, uint16_t* out)
{
    static const int order[6] = { 5, 4, 0, 1, 2, 3 };   /* Cr, Cb, Y0..Y3 */
    DcBits b;
    int    qscale, version, mbx, mby, i, done = 0;

    if (!s_ready)
        Dc_Init();
    if (n < 8 || ((uintptr_t)bytes & 1) || (w & 15) || (h & 15))
        return -1;
    b.p   = (const uint16_t*)bytes;
    b.end = b.p + n / 2;
    b.buf = 0;
    b.cnt = 0;
    Bits_Get(&b, 16);
    Bits_Get(&b, 16);
    qscale  = (int)Bits_Get(&b, 16);
    version = (int)Bits_Get(&b, 16);
    if (qscale <= 0 || version > 2)
        return -1;
    for (mbx = 0; mbx < w / 16; mbx++)
        for (mby = 0; mby < h / 16; mby++)
        {
            int16_t blocks[6][64];
            for (i = 0; i < 6; i++)
            {
                float f[64] __attribute__((aligned(8)));
                memset(f, 0, sizeof(f));
                Dc_Idct(f, Dc_Block(&b, f, qscale), blocks[order[i]]);
            }
            Dc_Mb565((const int16_t(*)[64])blocks, out + mby * 16 * w + mbx * 16, w);
            done++;
        }
    return done;
}
