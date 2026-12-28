/* audio_arm.c -- the console's side of the N64's audio library: what its signal processor did with each command, done here at once, eight samples at a time.
 *
 * The library (libultra/src/audio) walks its voices, asks each for up to 160 samples and says what to do with them: load, decode, resample, envelope, mix,
 * the reverb's delays. audio_arm.h turns each of those into a call. The buffers are the processor's, so are the results, bit for bit
 * (tools/arm/test/audiotest.c compares them with the Linux port's interpreter, linux/audio_hle.c, which has the story of each). */
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>
#include "audio_arm.h"

#define F_INIT 1
#define F_LOOP 2
#define F_LEFT 2
#define F_VOL 4
#define F_AUX 8

#define SIZE 4096
static uint8_t sB[SIZE + 64] __attribute__((aligned(16)));      /* the working buffers */
#define S16(at) ((int16_t *)&sB[(at) & (SIZE - 1)])

static unsigned sIn, sOut, sCount, sDryR, sWetL, sWetR;
static int16_t sVol[2], sTarget[2], sDry, sWet;
static int32_t sRate[2];
static int16_t sBook[512];
static const void *sLoop;

static inline int16_t clamp16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }

void au_buffer(unsigned f, unsigned in, unsigned out, unsigned count)
{
    if (f & F_AUX) { sDryR = in; sWetL = out; sWetR = count; }
    else { sIn = in; sOut = out; sCount = count; }
}

void au_volume(unsigned f, int v, unsigned t, unsigned r)
{
    const int side = f & F_LEFT ? 0 : 1;

    if (f & F_AUX) { sDry = (int16_t)v; sWet = (int16_t)r; }
    else if (f & F_VOL) sVol[side] = (int16_t)v;
    else { sTarget[side] = (int16_t)v; sRate[side] = (int32_t)(t << 16 | r); }
}

void au_clear(unsigned at, unsigned n) { if (at < SIZE) memset(&sB[at], 0, at + n > SIZE ? SIZE - at : n); }
void au_move(unsigned from, unsigned to, unsigned n) { if (from + n <= SIZE && to + n <= SIZE) memmove(&sB[to], &sB[from], n); }
void au_load(const void *p) { if (sIn < SIZE) memcpy(&sB[sIn], p, sIn + sCount > SIZE ? SIZE - sIn : sCount); }
void au_save(void *p) { if (sOut < SIZE) memcpy(p, &sB[sOut], sOut + sCount > SIZE ? SIZE - sOut : sCount); }
void au_book(unsigned n, const void *p) { memcpy(sBook, p, n > sizeof(sBook) ? sizeof(sBook) : n & ~1u); }
void au_loop(const void *p) { sLoop = p; }

/* out += in * gain */
void au_mix(int gain, unsigned in, unsigned out)
{
    const int16_t *s = S16(in);
    int16_t *d = S16(out);
    int n = (int)(sCount >> 1);

    for (; n >= 8; n -= 8, s += 8, d += 8) vst1q_s16(d, vqaddq_s16(vld1q_s16(d), vqdmulhq_n_s16(vld1q_s16(s), (int16_t)gain)));
    for (; n > 0; n--, s++, d++) *d = clamp16(*d + (*s * gain >> 15));
}

void au_interleave(unsigned left, unsigned right)
{
    const int16_t *l = S16(left), *r = S16(right);
    int16_t *d = S16(sOut);
    int n = (int)(sCount >> 1);

    for (; n >= 8; n -= 8, l += 8, r += 8, d += 16) { const int16x8x2_t v = { { vld1q_s16(l), vld1q_s16(r) } }; vst2q_s16(d, v); }
    for (; n > 0; n--) { *d++ = *l++; *d++ = *r++; }
}

/* ---- the pitch: four samples around each place, through a filter for the 64th of a sample it is at */
static const int16_t kTaps[64][4] = {
    {0x0c39, 0x66ad, 0x0d46, 0xffdf}, {0x0b39, 0x6696, 0x0e5f, 0xffd8},
    {0x0a44, 0x6669, 0x0f83, 0xffd0}, {0x095a, 0x6626, 0x10b4, 0xffc8},
    {0x087d, 0x65cd, 0x11f0, 0xffbf}, {0x07ab, 0x655e, 0x1338, 0xffb6},
    {0x06e4, 0x64d9, 0x148c, 0xffac}, {0x0628, 0x643f, 0x15eb, 0xffa1},
    {0x0577, 0x638f, 0x1756, 0xff96}, {0x04d1, 0x62cb, 0x18cb, 0xff8a},
    {0x0435, 0x61f3, 0x1a4c, 0xff7e}, {0x03a4, 0x6106, 0x1bd7, 0xff71},
    {0x031c, 0x6007, 0x1d6c, 0xff64}, {0x029f, 0x5ef5, 0x1f0b, 0xff56},
    {0x022a, 0x5dd0, 0x20b3, 0xff48}, {0x01be, 0x5c9a, 0x2264, 0xff3a},
    {0x015b, 0x5b53, 0x241e, 0xff2c}, {0x0101, 0x59fc, 0x25e0, 0xff1e},
    {0x00ae, 0x5896, 0x27a9, 0xff10}, {0x0063, 0x5720, 0x297a, 0xff02},
    {0x001f, 0x559d, 0x2b50, 0xfef4}, {0xffe2, 0x540d, 0x2d2c, 0xfee8},
    {0xffac, 0x5270, 0x2f0d, 0xfedb}, {0xff7c, 0x50c7, 0x30f3, 0xfed0},
    {0xff53, 0x4f14, 0x32dc, 0xfec6}, {0xff2e, 0x4d57, 0x34c8, 0xfebd},
    {0xff0f, 0x4b91, 0x36b6, 0xfeb6}, {0xfef5, 0x49c2, 0x38a5, 0xfeb0},
    {0xfedf, 0x47ed, 0x3a95, 0xfeac}, {0xfece, 0x4611, 0x3c85, 0xfeab},
    {0xfec0, 0x4430, 0x3e74, 0xfeac}, {0xfeb6, 0x424a, 0x4060, 0xfeaf},
    {0xfeaf, 0x4060, 0x424a, 0xfeb6}, {0xfeac, 0x3e74, 0x4430, 0xfec0},
    {0xfeab, 0x3c85, 0x4611, 0xfece}, {0xfeac, 0x3a95, 0x47ed, 0xfedf},
    {0xfeb0, 0x38a5, 0x49c2, 0xfef5}, {0xfeb6, 0x36b6, 0x4b91, 0xff0f},
    {0xfebd, 0x34c8, 0x4d57, 0xff2e}, {0xfec6, 0x32dc, 0x4f14, 0xff53},
    {0xfed0, 0x30f3, 0x50c7, 0xff7c}, {0xfedb, 0x2f0d, 0x5270, 0xffac},
    {0xfee8, 0x2d2c, 0x540d, 0xffe2}, {0xfef4, 0x2b50, 0x559d, 0x001f},
    {0xff02, 0x297a, 0x5720, 0x0063}, {0xff10, 0x27a9, 0x5896, 0x00ae},
    {0xff1e, 0x25e0, 0x59fc, 0x0101}, {0xff2c, 0x241e, 0x5b53, 0x015b},
    {0xff3a, 0x2264, 0x5c9a, 0x01be}, {0xff48, 0x20b3, 0x5dd0, 0x022a},
    {0xff56, 0x1f0b, 0x5ef5, 0x029f}, {0xff64, 0x1d6c, 0x6007, 0x031c},
    {0xff71, 0x1bd7, 0x6106, 0x03a4}, {0xff7e, 0x1a4c, 0x61f3, 0x0435},
    {0xff8a, 0x18cb, 0x62cb, 0x04d1}, {0xff96, 0x1756, 0x638f, 0x0577},
    {0xffa1, 0x15eb, 0x643f, 0x0628}, {0xffac, 0x148c, 0x64d9, 0x06e4},
    {0xffb6, 0x1338, 0x655e, 0x07ab}, {0xffbf, 0x11f0, 0x65cd, 0x087d},
    {0xffc8, 0x10b4, 0x6626, 0x095a}, {0xffd0, 0x0f83, 0x6669, 0x0a44},
    {0xffd8, 0x0e5f, 0x6696, 0x0b39}, {0xffdf, 0x0d46, 0x66ad, 0x0c39}
};

static inline int32x4_t two_places(const int16_t *w, unsigned a, const int16_t *x, unsigned b)
{
    return vpaddlq_s16(vqrdmulhq_s16(vcombine_s16(vld1_s16(w), vld1_s16(x)), vcombine_s16(vld1_s16(kTaps[a]), vld1_s16(kTaps[b]))));
}

void au_resample(unsigned f, unsigned pitch, void *state)
{
    int16_t *st = state, *d = S16(sOut), first[24];             /* the last four samples of before, and the first of the new ones */
    const int16_t *s = S16(sIn), *w = first;
    const uint32_t step = pitch << 1;
    uint32_t at = f & F_INIT ? 0 : (uint16_t)st[4];
    int n = (int)(sCount >> 1);

    if (f & F_INIT) memset(first, 0, 8);
    else memcpy(first, st, 8);
    memcpy(first + 4, s, 40);
    for (; n >= 4; n -= 4, d += 4)
    {
        const uint32_t a = at, b = a + step, c = b + step, e = c + step;

        if (a >> 16 >= 4) w = s - 4;
        {
            const int32x4_t p = two_places(&w[a >> 16], a >> 10 & 63, &w[b >> 16], b >> 10 & 63), q = two_places(&w[c >> 16], c >> 10 & 63, &w[e >> 16], e >> 10 & 63);

            vst1_s16(d, vqmovn_s32(vcombine_s32(vpadd_s32(vget_low_s32(p), vget_high_s32(p)), vpadd_s32(vget_low_s32(q), vget_high_s32(q)))));
        }
        at = e + step;
    }
    for (; n > 0; n--, at += step)
    {
        const int16_t *x = (at >> 16 >= 4 ? s - 4 : first) + (at >> 16), *t = kTaps[at >> 10 & 63];

        *d++ = clamp16((x[0] * t[0] + 0x4000 >> 15) + (x[1] * t[1] + 0x4000 >> 15) + (x[2] * t[2] + 0x4000 >> 15) + (x[3] * t[3] + 0x4000 >> 15));
    }
    memcpy(st, (at >> 16 >= 4 ? s - 4 : first) + (at >> 16), 8);
    st[4] = (int16_t)at;
}

/* ---- 4-bit ADPCM: 9 bytes, 16 samples. Each half of a frame is foretold from the last two samples; the book has what each of those, and each sample's
 * difference, does to the ones after it. The 16 samples of before come out first: the library takes what it hasn't used of them from there. */
static inline int16x8_t half(int16x8_t res, int32x4_t lo, int32x4_t hi, int16x8_t b2)
{
    const int16x8_t z = vdupq_n_s16(0);
    const int16x4_t rl = vget_low_s16(res), rh = vget_high_s16(res);
    int16x8_t s;

    lo = vaddq_s32(lo, vshll_n_s16(rl, 11));
    hi = vaddq_s32(hi, vshll_n_s16(rh, 11));
#define STEP(k, r, l) s = vextq_s16(z, b2, 8 - (k)); lo = vmlal_lane_s16(lo, vget_low_s16(s), r, l); hi = vmlal_lane_s16(hi, vget_high_s16(s), r, l);
    STEP(1, rl, 0) STEP(2, rl, 1) STEP(3, rl, 2)
#undef STEP
#define STEP(k, r, l) s = vextq_s16(z, b2, 8 - (k)); hi = vmlal_lane_s16(hi, vget_high_s16(s), r, l);
    STEP(4, rl, 3) STEP(5, rh, 0) STEP(6, rh, 1) STEP(7, rh, 2)
#undef STEP
    return vcombine_s16(vqshrn_n_s32(lo, 11), vqshrn_n_s32(hi, 11));
}

void au_adpcm(unsigned f, void *state)
{
    const uint8_t *s = &sB[sIn & (SIZE - 1)];
    int16_t *d = S16(sOut);
    int n = (int)(sCount >> 1);
    int16x8_t last;

    if (f & F_INIT) memset(d, 0, 32);
    else memcpy(d, f & F_LOOP ? sLoop : state, 32);
    d += 16;
    last = vld1q_s16(d - 8);
    for (; n > 0; n -= 16, s += 9, d += 16)
    {
        const int16_t *book = &sBook[(s[0] & 15) * 16];
        const int16x8_t b1 = vld1q_s16(book), b2 = vld1q_s16(book + 8), shift = vdupq_n_s16(s[0] >> 4);
        const int8x8_t v = vreinterpret_s8_u8(vld1_u8(s + 1));
        const int8x8x2_t nib = vzip_s8(vshr_n_s8(v, 4), vshr_n_s8(vshl_n_s8(v, 4), 4));
        int k;

        for (k = 0; k < 2; k++)
        {
            const int16x4_t t = vget_high_s16(last);
            const int32x4_t lo = vmlal_lane_s16(vmull_lane_s16(vget_low_s16(b1), t, 2), vget_low_s16(b2), t, 3);
            const int32x4_t hi = vmlal_lane_s16(vmull_lane_s16(vget_high_s16(b1), t, 2), vget_high_s16(b2), t, 3);

            last = half(vshlq_s16(vmovl_s8(nib.val[k]), shift), lo, hi, b2);
            vst1q_s16(d + 8 * k, last);
        }
    }
    memcpy(state, d - 16, 32);
}

/* ---- the volume: left and right each going towards a target, a step a sample; then the shares that go to the mix and to the reverb */
typedef struct Env { int32_t vol[2]; int16_t target[2]; int32_t rate[2]; int16_t dry, wet; } Env;

static inline int16x8_t ramp(int32_t *vol, int32_t rate, int32_t to)
{
    /* the next eight, and where that leaves it (the sums hold at the ends of 32 bits, and at the target) */
    static const int32_t k0[4] = { 0, 1, 2, 3 };
    const int32_t step = rate >> 3;
    const int32x4_t st = vdupq_n_s32(step), t = vdupq_n_s32(to);
    int32x4_t a = vqaddq_s32(vdupq_n_s32(*vol), vmulq_s32(vld1q_s32(k0), st)), b = vqaddq_s32(a, vshlq_n_s32(st, 2));
    int32_t v = *vol;

    if (rate > 0) { a = vminq_s32(a, t); b = vminq_s32(b, t); }
    else { a = vmaxq_s32(a, t); b = vmaxq_s32(b, t); }
    {
        const int64_t e = (int64_t)v + 8ll * step;

        *vol = rate > 0 ? (e > to ? to : (int32_t)e) : (e < to ? to : (int32_t)e);
    }
    return vcombine_s16(vshrn_n_s32(a, 16), vshrn_n_s32(b, 16));
}

void au_envelope(unsigned f, void *state)
{
    Env e;
    int16_t *s = S16(sIn), *dl = S16(sOut), *dr = S16(sDryR), *wl = S16(sWetL), *wr = S16(sWetR);
    int32_t to[2];
    int n = (int)(sCount >> 1), i, moving[2];
    const int aux = f & F_AUX;

    if (f & F_INIT)
    {
        for (i = 0; i < 2; i++) { e.vol[i] = (int32_t)sVol[i] * 65536; e.target[i] = sTarget[i]; e.rate[i] = sRate[i]; }
        e.dry = sDry;
        e.wet = sWet;
    }
    else memcpy(&e, state, sizeof(e));
    for (i = 0; i < 2; i++)
    {
        to[i] = (int32_t)e.target[i] * 65536;
        moving[i] = e.rate[i] != 0;
    }
#define ONE() do { \
        const int32_t l = *s * (e.vol[0] >> 16) >> 15, r = *s * (e.vol[1] >> 16) >> 15; \
        *dl = clamp16(*dl + (l * e.dry >> 15)); *dr = clamp16(*dr + (r * e.dry >> 15)); \
        if (aux) { *wl = clamp16(*wl + (l * e.wet >> 15)); *wr = clamp16(*wr + (r * e.wet >> 15)); } \
        for (i = 0; i < 2; i++) if (moving[i]) \
        { \
            int64_t v = (int64_t)e.vol[i] + (e.rate[i] >> 3); \
            if (e.rate[i] > 0 ? v > to[i] : v < to[i]) v = to[i]; \
            e.vol[i] = (int32_t)v; \
        } \
        s++; dl++; dr++; wl++; wr++; n--; } while (0)
    /* one that starts past its target is brought back to it after the first sample */
    if (n > 0 && ((moving[0] && (e.rate[0] > 0 ? e.vol[0] > to[0] : e.vol[0] < to[0])) || (moving[1] && (e.rate[1] > 0 ? e.vol[1] > to[1] : e.vol[1] < to[1])))) ONE();
    {
        int16x8_t vl = vdupq_n_s16((int16_t)(e.vol[0] >> 16)), vr = vdupq_n_s16((int16_t)(e.vol[1] >> 16));

        for (; n >= 8; n -= 8, s += 8, dl += 8, dr += 8, wl += 8, wr += 8)
        {
            const int16x8_t x = vld1q_s16(s);
            int16x8_t l, r;

            /* (each stands still once it has got there) */
            if (moving[0]) { if (e.vol[0] == to[0]) { moving[0] = 0; vl = vdupq_n_s16(e.target[0]); } else vl = ramp(&e.vol[0], e.rate[0], to[0]); }
            if (moving[1]) { if (e.vol[1] == to[1]) { moving[1] = 0; vr = vdupq_n_s16(e.target[1]); } else vr = ramp(&e.vol[1], e.rate[1], to[1]); }
            l = vqdmulhq_s16(x, vl);
            r = vqdmulhq_s16(x, vr);
            vst1q_s16(dl, vqaddq_s16(vld1q_s16(dl), vqdmulhq_n_s16(l, e.dry)));
            vst1q_s16(dr, vqaddq_s16(vld1q_s16(dr), vqdmulhq_n_s16(r, e.dry)));
            if (aux)
            {
                vst1q_s16(wl, vqaddq_s16(vld1q_s16(wl), vqdmulhq_n_s16(l, e.wet)));
                vst1q_s16(wr, vqaddq_s16(vld1q_s16(wr), vqdmulhq_n_s16(r, e.wet)));
            }
        }
    }
    while (n > 0) ONE();
    memcpy(state, &e, sizeof(e));
}

/* the reverb's low-pass: y = gain x + fc y' */
void au_lowpass(unsigned f, int gain, void *state)
{
    int16_t *st = state;
    const int16_t *s = S16(sIn);
    int16_t *d = S16(sOut);
    const int32_t fc = sBook[8];
    int32_t y = f & F_INIT ? 0 : st[0];
    int n = (int)(sCount >> 1);

    for (; n > 0; n--) { y = clamp16(*s++ * gain + fc * y >> 14); *d++ = (int16_t)y; }
    st[0] = (int16_t)y;
    st[1] = 0;
}
