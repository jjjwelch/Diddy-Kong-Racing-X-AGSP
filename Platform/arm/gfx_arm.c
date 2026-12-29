/* gfx_arm.c -- the console's rendering, from the game's display lists to a picture for the graphics chip.
 *
 * What the N64's two graphics processors do with a display list is worked out here once per picture and handed over as plain triangles (gpu_arm.h):
 *
 *   vertices     are transformed when the list loads them, and written once for all the triangles of a batch that share them. The chip clips to the
 *                screen and divides by w; only triangles that reach behind the camera are cut here (the fog of the cut edge is the N64's then)
 *   colours      the N64's colour combiner is a sum of products of the vertex colour, two constant colours and the texel. For a material it is worked
 *                out what it gives for a white and for a black texel as a function of the vertex colour (comb_of): the chip only goes from the one
 *                to the other by the texel, which is exact
 *   textures     are sent as the N64 has them, 16 bits a texel, not blown up to 32
 *   the order    opaque triangles that the depth buffer settles can go in any order (by material, near ones first), the sky behind everything can go
 *                after them, where nothing else is; the rest keeps its order
 *
 * The pads' and the port's menu (dkr_menu.c, dkr_overlay.c) draw with the few functions of dkr_gfx.h, at the end of this file. */
#include <arm_neon.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <GLES2/gl2.h>
#define uintptr_t n64_uintptr_t         /* (include/types.h has its own) */
#include <ultra64.h>
#include <structs.h>
#include <f3ddkr.h>

#include "dkr_gfx.h"
#include "dkr_settings.h"
#include "set_rsp_segment.h"
#undef uintptr_t
#include "arm.h"
#include "gpu_arm.h"

void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);

#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#define SCREEN_W320 320.0f
#define SCREEN_H240 240.0f

static GpuFrame *sF;                    /* the picture being described */
static uint32_t sPic;                   /* its number */
static int sW, sH;                      /* the screen */
static int sScreenWide;
static float sScale, sLeft;             /* the 4:3 picture on it: N64 x at x * sScale + sLeft */
unsigned gGfxDropped, gGfxTris, gGfxCut, gGfxBehind, gGfxAway, gGfxOff;

/* ================================================================================================ textures */
#define TEX_MAX 1024
#define TEX_HASH 2048
typedef struct Tex {
    uint32_t addr, end, tlut;           /* the texels it was made from, and the palette */
    uint16_t w, h;
    uint8_t fmt, siz, swapped, opaque;
    int32_t gpu;                        /* its number for the graphics chip */
    uint32_t used;                      /* the last picture that drew with it */
    float iu, iv;                       /* 1/32 of a texel -> 0..1 */
} Tex;
static Tex sTex[TEX_MAX];
static int sTexN;
static uint16_t sTexAt[TEX_HASH];       /* its place + 1; rebuilt when textures go */
static uint32_t sLow = 0xFFFFFFFFu, sHigh;      /* the memory they lie in */

/* the chip's numbers: one that is let go of comes back when the pictures that may name it are done */
static int32_t sFree[GPU_MAX_TEX];
static int sFreeN, sNext = 1;
static struct { int32_t tex; uint32_t pic; } sGone[GPU_MAX_TEX];
static uint32_t sGoneAt, sGoneN;
#define KEEP 4

static void upload(int32_t tex, int w, int h, uint32_t format, uint32_t type, void *data)
{
    static GpuUpload *q;                /* (textures can be let go of between two pictures) */
    static uint32_t qn, qm;
    uint32_t i;

    if (tex != 0)
    {
        if (qn == qm)
        {
            GpuUpload *n = realloc(q, (qm ? qm * 2 : 256) * sizeof(*n));

            if (n == NULL) { free(data); return; }
            q = n;
            qm = qm ? qm * 2 : 256;
        }
        q[qn].tex = tex; q[qn].w = (uint16_t)w; q[qn].h = (uint16_t)h; q[qn].format = format; q[qn].type = type; q[qn].data = data;
        qn++;
        return;
    }
    /* tex 0: the picture is done, all of them go with it */
    if (sF->upMax < qn)
    {
        GpuUpload *n = realloc(sF->up, qm * sizeof(*n));

        if (n == NULL) return;
        sF->up = n;
        sF->upMax = qm;
    }
    for (i = 0; i < qn; i++) sF->up[i] = q[i];
    sF->nup = qn;
    qn = 0;
}

static void tex_let_go(int32_t t)
{
    uint32_t at = (sGoneAt + sGoneN) % GPU_MAX_TEX;

    if (t == 0 || sGoneN == GPU_MAX_TEX) return;
    sGone[at].tex = t;
    sGone[at].pic = sPic;
    sGoneN++;
}

static void tex_gone(void)
{
    while (sGoneN > 0 && sPic - sGone[sGoneAt].pic >= KEEP)
    {
        upload(sGone[sGoneAt].tex, 0, 0, 0, 0, NULL);
        sFree[sFreeN++] = sGone[sGoneAt].tex;
        sGoneAt = (sGoneAt + 1) % GPU_MAX_TEX;
        sGoneN--;
    }
}

static int32_t tex_number(void) { return sFreeN > 0 ? sFree[--sFreeN] : sNext < GPU_MAX_TEX ? sNext++ : 0; }

static uint32_t tex_hash(uint32_t addr, uint32_t tlut, uint32_t wh, uint32_t kind)
{
    uint32_t h = (addr >> 3) * 2654435761u;

    h = (h ^ (tlut >> 1)) * 16777619u;
    h = (h ^ wh) * 16777619u;
    h = (h ^ kind) * 16777619u;
    return (h ^ h >> 15) & (TEX_HASH - 1);
}
#define TEX_KIND(f, s, w) ((uint32_t)(f) << 8 | (uint32_t)(s) << 4 | (uint32_t)(w))

static void tex_rehash(void)
{
    int i;

    memset(sTexAt, 0, sizeof(sTexAt));
    for (i = 0; i < sTexN; i++)
    {
        const Tex *t = &sTex[i];
        uint32_t h = tex_hash(t->addr, t->tlut, (uint32_t)t->w << 16 | t->h, TEX_KIND(t->fmt, t->siz, t->swapped));

        while (sTexAt[h]) h = (h + 1) & (TEX_HASH - 1);
        sTexAt[h] = (uint16_t)(i + 1);
    }
}

static uint32_t sTexGen;                /* counts the times textures went: what is bound is looked up again */

/* The game gives memory back (src/memory.c, every time it does): the textures made from it are out of date. Their addresses are handed out again to the
 * next level's. */
void pc_gfx_invalidate_range(const void *addr, s32 size)
{
    const uint32_t lo = (uint32_t)addr, hi = lo + (uint32_t)size;
    int i, gone = 0;

    if (hi <= sLow || lo >= sHigh) return;
    for (i = 0; i < sTexN;)
    {
        Tex *t = &sTex[i];

        if ((t->addr < hi && t->end > lo) || (t->tlut >= lo && t->tlut < hi))
        {
            tex_let_go(t->gpu);
            *t = sTex[--sTexN];
            gone = 1;
        }
        else i++;
    }
    if (gone) { tex_rehash(); sTexGen++; }
}

static int row_bytes(int siz, int w) { return siz == G_IM_SIZ_4b ? (w + 1) / 2 : w << (siz - 1); }

/* The rows of a texture loaded without the swap of its odd rows (dxt 0) are stored swapped: the two halves of each 8 bytes exchanged (of each 16 for
 * 32-bit texels, which lie in two banks). */
static uint8_t sPlain[256 * 256 * 4];
static const uint8_t *unswap(const uint8_t *src, int siz, int rb, int h)
{
    const int unit = siz == G_IM_SIZ_32b ? 8 : 4, total = rb * h;
    int x, y;

    if (total > (int)sizeof(sPlain)) return src;
    if ((rb & (2 * unit - 1)) == 0)
        for (y = 0; y < h; y++)
        {
            const uint32_t *s = (const uint32_t *)(src + y * rb);
            uint32_t *d = (uint32_t *)(sPlain + y * rb);

            if (!(y & 1)) memcpy(d, s, rb);
            else if (unit == 4) for (x = 0; x < rb / 4; x += 2) { d[x] = s[x + 1]; d[x + 1] = s[x]; }
            else for (x = 0; x < rb / 4; x += 4) { d[x] = s[x + 2]; d[x + 1] = s[x + 3]; d[x + 2] = s[x]; d[x + 3] = s[x + 1]; }
        }
    else
        for (y = 0; y < h; y++)
            for (x = 0; x < rb; x++)
            {
                const int at = y * rb + x, from = y & 1 ? at ^ unit : at;

                sPlain[at] = src[from < total ? from : at];
            }
    return sPlain;
}

/* the N64's texels as the graphics chip takes them; whether alpha is 1 everywhere */
static void *convert(const uint8_t *s, int fmt, int siz, int w, int h, const uint8_t *tlut, uint32_t *format, uint32_t *type, uint8_t *opaque)
{
    const int n = w * h;
    int i, y, x;
    unsigned all = 1;

    if (fmt == G_IM_FMT_RGBA && siz == G_IM_SIZ_32b)
    {
        uint32_t *d = malloc(n * 4), a = 0xFFFFFFFFu;

        if (d == NULL) return NULL;
        memcpy(d, s, n * 4);
        for (i = 0; i < n; i++) a &= d[i];
        *opaque = a >> 24 == 255;
        *format = GL_RGBA;
        *type = GL_UNSIGNED_BYTE;
        return d;
    }
    {
        uint16_t *d = malloc(n * 2 + 2);

        if (d == NULL) return NULL;
        if ((fmt == G_IM_FMT_RGBA && siz == G_IM_SIZ_16b) || fmt == G_IM_FMT_CI)
        {
            const int four = siz == G_IM_SIZ_4b, rb = row_bytes(siz, w);

            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                {
                    const uint8_t *p = fmt == G_IM_FMT_RGBA ? &s[(y * w + x) * 2]
                                       : &tlut[(four ? (x & 1 ? s[y * rb + (x >> 1)] & 15 : s[y * rb + (x >> 1)] >> 4) : s[y * rb + x]) * 2];
                    const unsigned t = p[0] << 8 | p[1];

                    d[y * w + x] = (uint16_t)t;
                    all &= t;
                }
            *opaque = all & 1;
            *format = GL_RGBA;
            *type = GL_UNSIGNED_SHORT_5_5_5_1;
            return d;
        }
        /* intensity and alpha, a byte each */
        {
            uint8_t *o = (uint8_t *)d;
            unsigned a = 255;

            for (i = 0; i < n; i++)
            {
                unsigned v, l, al;

                if (siz == G_IM_SIZ_16b) { l = s[i * 2]; al = s[i * 2 + 1]; }
                else if (siz == G_IM_SIZ_8b)
                {
                    v = s[i];
                    if (fmt == G_IM_FMT_IA) { l = (v >> 4) * 17; al = (v & 15) * 17; }
                    else l = al = v;
                }
                else
                {
                    v = i & 1 ? s[i >> 1] & 15 : s[i >> 1] >> 4;
                    if (fmt == G_IM_FMT_IA) { l = v >> 1; l = l << 5 | l << 2 | l >> 1; al = v & 1 ? 255 : 0; }
                    else l = al = v * 17;
                }
                o[i * 2] = (uint8_t)l;
                o[i * 2 + 1] = (uint8_t)al;
                a &= al;
            }
            *opaque = a == 255;
            *format = GL_LUMINANCE_ALPHA;
            *type = GL_UNSIGNED_BYTE;
        }
        return d;
    }
}

static int is_pot(int v) { return (v & (v - 1)) == 0; }

/* a texture that repeats and isn't a power of two wide or high: the chip can't repeat it so, it is drawn out to one */
static void *to_pot(void *data, int *w, int *h, int bytes)
{
    int pw = 1, ph = 1, x, y;
    uint8_t *d, *s = data;

    while (pw < *w) pw <<= 1;
    while (ph < *h) ph <<= 1;
    d = malloc(pw * ph * bytes);
    if (d == NULL) return data;
    for (y = 0; y < ph; y++)
        for (x = 0; x < pw; x++) memcpy(d + (y * pw + x) * bytes, s + ((y * *h / ph) * *w + x * *w / pw) * bytes, bytes);
    free(data);
    *w = pw;
    *h = ph;
    return d;
}

/* ---- what the list says about textures: the two tiles that are drawn with (TEXEL0, TEXEL1), and what was loaded where in texture memory */
typedef struct Tile { uint8_t fmt, siz, pal, wu, wv, repeat; uint16_t tmem, w, h, uls, ult; } Tile;
static Tile sTile[2];
static uint32_t sTimg, sTlut;
static struct { uint32_t addr; uint16_t tmem; uint8_t swapped; } sLoad[4];
static unsigned sLoadAt, sLoadTmem;

static Tex *tile_texture(const Tile *t)
{
    uint32_t addr = 0, tlut = 0, h;
    int i, swapped = 0, rb, w, hh;
    Tex *x;

    for (i = 0; i < 4; i++)             /* the latest first */
    {
        const unsigned k = (sLoadAt - 1 - i) & 3;

        if (sLoad[k].addr && sLoad[k].tmem == t->tmem) { addr = sLoad[k].addr; swapped = sLoad[k].swapped; break; }
    }
    if (addr == 0 && t == &sTile[0]) { addr = sLoad[(sLoadAt - 1) & 3].addr; swapped = sLoad[(sLoadAt - 1) & 3].swapped; }
    if (addr == 0 || t->w == 0 || t->h == 0 || t->w * t->h > 256 * 256) return NULL;
    if (t->fmt == G_IM_FMT_CI)
    {
        if (sTlut == 0) return NULL;
        tlut = sTlut + (t->siz == G_IM_SIZ_4b ? t->pal * 32u : 0);
    }
    h = tex_hash(addr, tlut, (uint32_t)t->w << 16 | t->h, TEX_KIND(t->fmt, t->siz, swapped));
    for (; sTexAt[h]; h = (h + 1) & (TEX_HASH - 1))
    {
        x = &sTex[sTexAt[h] - 1];
        if (x->addr == addr && x->tlut == tlut && x->w == t->w && x->h == t->h && x->fmt == t->fmt && x->siz == t->siz && x->swapped == swapped)
        {
            x->used = sPic;
            return x;
        }
    }
    if (sTexN == TEX_MAX)               /* the one that has gone unused the longest */
    {
        int old = 0;

        for (i = 1; i < sTexN; i++) if (sPic - sTex[i].used > sPic - sTex[old].used) old = i;
        tex_let_go(sTex[old].gpu);
        sTex[old] = sTex[--sTexN];
        tex_rehash();
        sTexGen++;
        for (h = tex_hash(addr, tlut, (uint32_t)t->w << 16 | t->h, TEX_KIND(t->fmt, t->siz, swapped)); sTexAt[h]; h = (h + 1) & (TEX_HASH - 1)) {}
    }
    x = &sTex[sTexN];
    rb = row_bytes(t->siz, t->w);
    x->addr = addr; x->end = addr + rb * t->h; x->tlut = tlut;
    x->w = t->w; x->h = t->h; x->fmt = t->fmt; x->siz = t->siz; x->swapped = (uint8_t)swapped;
    x->used = sPic;
    {
        uint32_t format, type;
        const uint8_t *s = (const uint8_t *)addr;
        void *d;

        if (swapped) s = unswap(s, t->siz, rb, t->h);
        d = convert(s, t->fmt, t->siz, t->w, t->h, (const uint8_t *)tlut, &format, &type, &x->opaque);
        x->gpu = d ? tex_number() : 0;
        if (x->gpu == 0) { free(d); return NULL; }
        w = t->w;
        hh = t->h;
        if (t->repeat && (!is_pot(w) || !is_pot(hh))) d = to_pot(d, &w, &hh, type == GL_UNSIGNED_BYTE && format == GL_RGBA ? 4 : 2);
        upload(x->gpu, w, hh, format, type, d);
    }
    x->iu = 1.0f / (32.0f * t->w);
    x->iv = 1.0f / (32.0f * t->h);
    if (addr < sLow) sLow = addr;
    if (tlut && tlut < sLow) sLow = tlut;
    if (x->end > sHigh) sHigh = x->end;
    if (tlut + 512 > sHigh) sHigh = tlut + 512;
    sTexN++;
    sTexAt[h] = (uint16_t)sTexN;
    return x;
}

/* ================================================================================================ the colour combiner */
/* What it gives, for a white texel ([0]) and a black one ([1]), as a function of the vertex colour S and its alpha A: c0 + c1 S + c2 A + c3 S A in r, g and
 * b; alpha is the fourth, a function of A alone (its S is A). */
typedef struct Comb {
    float32x4_t c0[2], c1[2], c2[2], c3[2];
    uint32_t key[5];
    uint32_t used;
    uint8_t pass, black, nota, two, water, constant, same;  /* same: a black texel gives the same colour as a white one; pass: the vertex colour as it is; black: nothing comes of a black texel; constant: S isn't used */
    int16_t alpha;                                      /* what alpha always is with a white texel, or -1 */
    uint32_t k, ofs, col;
} Comb;
static uint32_t sCc0, sCc1, sModeH, sModeL, sPrim, sEnv, sFogCol, sBlendCol, sFillCol;     /* (colours: bytes r g b a) */

#define CH(c, i) (((c) >> (8 * (i)) & 255) * (1.0f / 255.0f))
static float cc_in(unsigned m, int ch, float s, float a, float t, const float *comb)
{
    switch (m)
    {
        case G_CCMUX_COMBINED: return comb[ch];
        case G_CCMUX_TEXEL0: case G_CCMUX_TEXEL1: return t;
        case G_CCMUX_PRIMITIVE: return CH(sPrim, ch);
        case G_CCMUX_SHADE: return s;
        case G_CCMUX_ENVIRONMENT: return CH(sEnv, ch);
        case G_CCMUX_1: return 1.0f;
        default: return 0.0f;
    }
}
static float cc_mul(unsigned m, int ch, float s, float a, float t, const float *comb)
{
    switch (m)
    {
        case G_CCMUX_COMBINED_ALPHA: return comb[3];
        case G_CCMUX_TEXEL0_ALPHA: case G_CCMUX_TEXEL1_ALPHA: return t;
        case G_CCMUX_PRIMITIVE_ALPHA: return CH(sPrim, 3);
        case G_CCMUX_SHADE_ALPHA: return a;
        case G_CCMUX_ENV_ALPHA: return CH(sEnv, 3);
        case G_CCMUX_1: return 0.0f;                    /* (6 is the key's scale here) */
        default: return cc_in(m, ch, s, a, t, comb);
    }
}
static float cc_alpha(unsigned m, float a, float t, const float *comb)
{
    switch (m)
    {
        case G_ACMUX_COMBINED: return comb[3];
        case G_ACMUX_TEXEL0: case G_ACMUX_TEXEL1: return t;
        case G_ACMUX_PRIMITIVE: return CH(sPrim, 3);
        case G_ACMUX_SHADE: return a;
        case G_ACMUX_ENVIRONMENT: return CH(sEnv, 3);
        case G_ACMUX_1: return 1.0f;
        default: return 0.0f;
    }
}

static void cc_run(float s, float a, float t, float *out)
{
    const uint32_t x = sCc0, y = sCc1;
    float one[4], comb[4] = { s, s, s, a };
    int i;

    for (i = 0; i < 3; i++)
        one[i] = (cc_in(x >> 20 & 15, i, s, a, t, comb) - cc_in(y >> 28 & 15, i, s, a, t, comb)) * cc_mul(x >> 15 & 31, i, s, a, t, comb) + cc_in(y >> 15 & 7, i, s, a, t, comb);
    one[3] = (cc_alpha(x >> 12 & 7, a, t, comb) - cc_alpha(y >> 12 & 7, a, t, comb)) * cc_alpha(x >> 9 & 7, a, t, comb) + cc_alpha(y >> 9 & 7, a, t, comb);
    if ((sModeH & (3 << G_MDSFT_CYCLETYPE)) != G_CYC_2CYCLE) { memcpy(out, one, sizeof(one)); return; }
    for (i = 0; i < 3; i++)
        out[i] = (cc_in(x >> 5 & 15, i, s, a, t, one) - cc_in(y >> 24 & 15, i, s, a, t, one)) * cc_mul(x & 31, i, s, a, t, one) + cc_in(y >> 6 & 7, i, s, a, t, one);
    out[3] = (cc_alpha(y >> 21 & 7, a, t, one) - cc_alpha(y >> 3 & 7, a, t, one)) * cc_alpha(y >> 18 & 7, a, t, one) + cc_alpha(y & 7, a, t, one);
}

static inline uint32_t to_bytes(float32x4_t v)
{
    const uint16x4_t n = vqmovn_u32(vcvtq_u32_f32(vaddq_f32(vmulq_n_f32(v, 255.0f), vdupq_n_f32(0.5f))));   /* (negative: 0) */

    return vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(n, n))), 0);
}

#define COMBS 64
static Comb sCombs[COMBS];

static const Comb *comb_of(void)
{
    const uint32_t key[5] = { sCc0, sCc1, sModeH & 3 << G_MDSFT_CYCLETYPE, sPrim, sEnv };
    uint32_t h = 0;
    Comb *c;
    int i, t;

    for (i = 0; i < 5; i++) h = (h ^ key[i]) * 16777619u;
    c = &sCombs[(h ^ h >> 13 ^ h >> 21) & (COMBS - 1)];
    if (c->used && memcmp(c->key, key, sizeof(key)) == 0) return c;
    memset(c, 0, sizeof(*c));
    memcpy(c->key, key, sizeof(key));
    c->used = 1;
    for (t = 0; t < 2; t++)
    {
        float p[4][4], c0[4], c1[4], c2[4], c3[4];

        cc_run(0, 0, 1.0f - t, p[0]);
        cc_run(1, 0, 1.0f - t, p[1]);
        cc_run(0, 1, 1.0f - t, p[2]);
        cc_run(1, 1, 1.0f - t, p[3]);
        for (i = 0; i < 3; i++) { c0[i] = p[0][i]; c1[i] = p[1][i] - p[0][i]; c2[i] = p[2][i] - p[0][i]; c3[i] = p[3][i] - p[2][i] - p[1][i] + p[0][i]; }
        c0[3] = p[0][3]; c1[3] = p[2][3] - p[0][3]; c2[3] = c3[3] = 0.0f;
        c->c0[t] = vld1q_f32(c0); c->c1[t] = vld1q_f32(c1); c->c2[t] = vld1q_f32(c2); c->c3[t] = vld1q_f32(c3);
        if (t == 0)
        {
            c->pass = c->constant = 1;
            for (i = 0; i < 4; i++)
            {
                if (fabsf(c0[i]) > 1e-4f || fabsf(c1[i] - 1.0f) > 1e-4f || fabsf(c2[i]) > 1e-4f || fabsf(c3[i]) > 1e-4f) c->pass = 0;
                if (fabsf(c1[i]) > 1e-4f || fabsf(c2[i]) > 1e-4f || fabsf(c3[i]) > 1e-4f) c->constant = 0;
            }
            c->col = to_bytes(c->c0[0]);
            c->alpha = fabsf(c1[3]) < 1e-4f ? (int16_t)(c->col >> 24) : -1;
        }
        else
        {
            float a0[4], a1[4];

            c->black = c->same = 1;
            for (i = 0; i < 3; i++) if (fabsf(c0[i]) > 1e-4f || fabsf(c1[i]) > 1e-4f || fabsf(c2[i]) > 1e-4f || fabsf(c3[i]) > 1e-4f) { c->black = 0; c->constant = 0; }
            {
                const float32x4_t d = vmaxq_f32(vmaxq_f32(vabdq_f32(c->c0[0], c->c0[1]), vabdq_f32(c->c1[0], c->c1[1])),
                                                vmaxq_f32(vabdq_f32(c->c2[0], c->c2[1]), vabdq_f32(c->c3[0], c->c3[1])));

                for (i = 0; i < 3; i++) if (((const float *)&d)[i] > 1e-4f) c->same = 0;
            }
            vst1q_f32(a0, c->c0[0]);
            vst1q_f32(a1, c->c1[0]);
            c->nota = fabsf(a0[3] - c0[3]) < 1e-4f && fabsf(a1[3] - c1[3]) < 1e-4f;
        }
    }
    /* two textures: the blinking lights go from one to the other by the primitive colour, the water by the vertices' */
    if ((sCc0 >> 20 & 15) == G_CCMUX_TEXEL1 && (sCc1 >> 28 & 15) == G_CCMUX_TEXEL0 && (sCc1 >> 15 & 7) == G_CCMUX_TEXEL0)
    {
        if ((sCc0 >> 15 & 31) == G_CCMUX_PRIMITIVE) { c->two = 1; c->k = sPrim; }
        else if ((sCc0 >> 15 & 31) == G_CCMUX_SHADE)
        {
            float o[4];

            c->water = 1;               /* what comes of the mix after that: the environment's colour over it */
            cc_run(0, 1, 0, o);
            c->ofs = to_bytes(vld1q_f32(o)) & 0xFFFFFFu;
            {
                float w[4];

                cc_run(0, 1, 1, w);
                for (i = 0; i < 3; i++) w[i] -= o[i];
                c->k = to_bytes(vld1q_f32(w));
            }
        }
    }
    return c;
}

/* ================================================================================================ the state, and what it makes of triangles */
static uint32_t sGeo;
static int16_t sFogMul, sFogOfs;
static float sVpSx, sVpSy, sVpTx, sVpTy;                /* the viewport */
static float sScis[4], sVpClip[4];                      /* the scissor, and the viewport's own edges: nothing is drawn outside both */
static int sDirty;                                      /* anything a material is made of has changed */
static int sTexOn;

/* where things go on a wide screen: see dkr_gfx.h and include/f3ddkr.h */
static int sWideFrame, sWideWorld, sSpace;
static float sSpaceShift;

typedef struct Place { int mode; float ax, bx, ay, by; } Place;         /* clip space of the game's viewport to the screen's: x * ax + w * bx */

static void screen_map(int mode, float *xs, float *xo, float *ys, float *yo)
{
    *ys = (float)sH / SCREEN_H240;
    *yo = 0.0f;
    if (mode == GFX_WIDE_3D || mode == GFX_WIDE_COVER) { *xs = (float)sW / SCREEN_W320; *xo = 0.0f; }
    else { *xs = sScale; *xo = sLeft; }
    if (mode == GFX_WIDE_COVER) { const float y = *ys * *xs / sScale; *yo = 120.0f * (*ys - y); *ys = y; }
}

/* N64 pixels to the screen's clip space: x * ax + bx, y * ay + by */
static void pixel_place(Place *p, int mode, float dx)
{
    float xs, xo, ys, yo;

    screen_map(mode, &xs, &xo, &ys, &yo);
    p->mode = mode;
    p->ax = xs * 2.0f / sW;
    p->bx = (dx * xs + xo) * 2.0f / sW - 1.0f;
    p->ay = -ys * 2.0f / sH;
    p->by = 1.0f - yo * 2.0f / sH;
}

static void view_place(Place *p, int mode, float dx)
{
    Place q;

    pixel_place(&q, mode, dx);
    p->mode = mode;
    p->ax = sVpSx * q.ax;
    p->bx = sVpTx * q.ax + q.bx;
    p->ay = -sVpSy * q.ay;
    p->by = sVpTy * q.ay + q.by;
}

static int space_mode(void)
{
    switch (sSpace)
    {
        case G_DKR_SPACE_WIDE: case G_DKR_SPACE_WIDE_LEFT: case G_DKR_SPACE_WIDE_RIGHT: case G_DKR_SPACE_WIDE_SHIFT: return GFX_WIDE_2D;
        case G_DKR_SPACE_COVER: return GFX_WIDE_COVER;
        default: return GFX_WIDE_OFF;
    }
}

static float space_shift(void)
{
    switch (sSpace)
    {
        case G_DKR_SPACE_WIDE_LEFT: return GFX_WIDE_X0;
        case G_DKR_SPACE_WIDE_RIGHT: return GFX_WIDE_X1 - SCREEN_W320;
        case G_DKR_SPACE_WIDE_SHIFT: return sSpaceShift;
        default: return 0.0f;
    }
}

static float fmax2(float a, float b) { return a > b ? a : b; }
static float fmin2(float a, float b) { return a < b ? a : b; }

/* the part of the screen that is drawn to; 0 when there is none. (Rectangles don't know of the viewport.) */
static int scissor(int mode, int flat, int16_t *out)
{
    float xs, xo, ys, yo;
    const float x0 = flat ? sScis[0] : fmax2(sScis[0], sVpClip[0]), y0 = flat ? sScis[1] : fmax2(sScis[1], sVpClip[1]);
    const float x1 = flat ? sScis[2] : fmin2(sScis[2], sVpClip[2]), y1 = flat ? sScis[3] : fmin2(sScis[3], sVpClip[3]);
    int l, t, r, b;

    screen_map(mode, &xs, &xo, &ys, &yo);
    l = (int)floorf(x0 * xs + xo + 0.5f); r = (int)floorf(x1 * xs + xo + 0.5f);
    t = (int)floorf(y0 * ys + yo + 0.5f); b = (int)floorf(y1 * ys + yo + 0.5f);
    if (mode == GFX_WIDE_2D)
    {
        /* the N64 screen's edges are the screen's: 2D that is widened isn't cut back to 4:3 */
        if (x0 > -0.5f && x0 <= 0.0f) l = 0;
        if (x1 >= 320.0f && x1 < (flat ? 321.5f : 320.5f)) r = sW;
    }
    else if (mode == GFX_WIDE_OFF)
    {
        if (l < (int)(sLeft + 0.5f)) l = (int)(sLeft + 0.5f);
        if (r > (int)(320.0f * sScale + sLeft + 0.5f)) r = (int)(320.0f * sScale + sLeft + 0.5f);
    }
    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > sW) r = sW;
    if (b > sH) b = sH;
    if (r <= l || b <= t) return 0;
    out[0] = (int16_t)l; out[1] = (int16_t)t; out[2] = (int16_t)(r - l); out[3] = (int16_t)(b - t);
    return 1;
}

/* ---- materials: each once a picture */
#define MAT_HASH 1024
static uint16_t sMatOf[MAT_HASH];
static uint32_t sMatPic[MAT_HASH];

static struct {
    const Comb *comb;
    const Tex *tex;                     /* TEXEL0, or none */
    int mode;                           /* where on the screen (GFX_WIDE_*) */
    int fog;                            /* 0 none, 1 by depth, 2 the vertices' alpha */
    int bake;                           /* the fog's colour is mixed into the vertices', not into every pixel */
    uint32_t fogCol;
    unsigned needs;                     /* the GPU_FOGGED... that make a difference to how it is drawn */
    int far, flat, decal;               /* the backdrop's depth; no depth; a little nearer */
    uint32_t ofs;
    int ofsUsed;
    uint16_t mi;                        /* its number in the picture */
    GpuMat *m;                          /* none: nothing is drawn (the scissor is empty) */
    float iu, iv;
    uint32_t gen;
} sM;

static GpuMat *mat_use(const GpuMat *want, uint16_t *mi)
{
    uint32_t h = (uint32_t)want->tex * 2654435761u, k;
    const uint32_t *p = (const uint32_t *)want;
    GpuMat *m;

    for (k = 0; k < sizeof(*want) / 4; k++) h = (h ^ p[k]) * 16777619u;
    for (h = (h ^ h >> 15) & (MAT_HASH - 1); sMatPic[h] == sPic; h = (h + 1) & (MAT_HASH - 1))
        if (memcmp(&sF->mat[sMatOf[h]], want, sizeof(*want)) == 0) { *mi = sMatOf[h]; return &sF->mat[*mi]; }
    if (sF->nmat >= MAT_HASH * 3 / 4) { gGfxDropped++; return NULL; }
    sMatPic[h] = sPic;
    sMatOf[h] = *mi = (uint16_t)sF->nmat++;
    m = &sF->mat[*mi];
    *m = *want;
    return m;
}

/* ---- the order things are drawn in (gpu_arm.h GPU_LOOSE...). A phase ends where something opaque comes that may not go before what was drawn without a
 * look at the depth. */
static struct { int n, loose, order, blocked; } sPh;
#define AREAS 16
static int16_t sArea[AREAS][4];         /* the parts of the screen something has been drawn to with a depth */
static int sAreas;

static int overlaps(const int16_t *a)
{
    int i;

    for (i = 0; i < sAreas; i++)
        if (a[0] < sArea[i][0] + sArea[i][2] && sArea[i][0] < a[0] + a[2] && a[1] < sArea[i][1] + sArea[i][3] && sArea[i][1] < a[1] + a[3]) return 1;
    return 0;
}

static void phase_next(void) { if (sPh.n < 255) sPh.n++; sPh.loose = sPh.order = sPh.blocked = 0; }

static void placed(GpuMat *w)
{
    if (w->test && w->write && w->list != GPU_BLENDED && !w->decal)
    {
        if (sPh.blocked) phase_next();
        w->place = GPU_LOOSE;
        sPh.loose = 1;
        if (sAreas == 0 || memcmp(sArea[sAreas - 1], w->sc, 8) != 0) { if (sAreas < AREAS) memcpy(sArea[sAreas++], w->sc, 8); }
        return;
    }
    if (!w->test && !w->write)
    {
        /* before anything with a depth: the backdrop */
        if (!overlaps(w->sc) && sAreas < AREAS)
        {
            if (sPh.loose || sPh.order) phase_next();
            w->place = GPU_BACK;
            w->test = 1;
            return;
        }
        sPh.blocked = 1;
    }
    w->place = GPU_ORDER;
    sPh.order = 1;
}

/* the material for the state as it is, and the rest of sM. `flat`: a rectangle, or the port's menu (no depth, no fog) */
static void material(int textured, int mode, int flat)
{
    GpuMat w;
    const int zb = !flat && (sGeo & G_ZBUFFER) != 0;
    const uint32_t ml = sModeL;
    const int two = (sModeH & (3 << G_MDSFT_CYCLETYPE)) == G_CYC_2CYCLE;
    const int bs = two ? 16 : 18;       /* the last cycle's blender inputs: p at bs + 12, a at + 8, m at + 4, b at + 0 */
    const Comb *c = comb_of();
    const Tex *t0 = textured ? tile_texture(&sTile[0]) : NULL, *t1 = NULL;
    int blend, ref = 0;

    memset(&w, 0, sizeof(w));
    sM.comb = c;
    sM.tex = t0;
    sM.mode = mode;
    sM.gen = sTexGen;
    sM.m = NULL;
    sDirty = 0;
    if (!scissor(mode, flat, w.sc)) return;
    if (t0 && (c->two || c->water))
    {
        t1 = tile_texture(&sTile[1]);
        if (t1 && sM.gen != sTexGen) { t0 = tile_texture(&sTile[0]); sM.tex = t0; sM.gen = sTexGen; }
    }
    w.test = zb && (ml & Z_CMP);
    w.write = zb && (ml & Z_UPD);
    w.decal = w.test && (ml & ZMODE_DEC) == ZMODE_DEC;
    blend = (ml & FORCE_BL) && (ml >> (bs + 4) & 3) == G_BL_CLR_MEM && (ml >> bs & 3) == G_BL_1MA;
    if (flat && (sModeH & (3 << G_MDSFT_CYCLETYPE)) == G_CYC_COPY) { blend = 0; ref = 128; }            /* a copy leaves out the clear texels */
    if (ml & CVG_X_ALPHA && !blend) ref = 128;
    else if ((ml & 3 << G_MDSFT_ALPHACOMPARE) == G_AC_THRESHOLD) ref = sBlendCol >> 24;
    w.fog = !flat && (ml >> 30) == G_BL_CLR_FOG;
    sM.fog = !w.fog ? 0 : sGeo & G_FOG ? 1 : 2;
    if (w.fog) w.fogCol = sFogCol & 0xFFFFFFu;
    if (t0)
    {
        w.textured = 1;
        w.tex = t0->gpu;
        w.nota = c->nota || t0->opaque;
        w.env = t1 && c->two ? GPU_ENV_TWO : t1 && c->water ? GPU_ENV_WATER : c->black ? GPU_ENV_MUL : GPU_ENV_LERP;
        w.filter = (sModeH & (3 << G_MDSFT_TEXTFILT)) != G_TF_POINT && dkr_setting(DKR_SET_TEXTURES) != DKR_TEXTURES_SHARP;
        w.wu = sTile[0].wu;
        w.wv = sTile[0].wv;
        if (w.env >= GPU_ENV_TWO)
        {
            w.tex2 = t1->gpu;
            w.wu2 = sTile[1].wu;
            w.wv2 = sTile[1].wv;
            w.su2 = t1->iu / t0->iu;
            w.sv2 = t1->iv / t0->iv;
            w.k = c->k & 0xFFFFFFu;
            w.nota = c->nota || (t0->opaque && (t1->opaque || w.env == GPU_ENV_WATER));
            if (w.env == GPU_ENV_TWO) w.k = c->k;
        }
        sM.iu = t0->iu;
        sM.iv = t0->iv;
        if (w.env == GPU_ENV_LERP && c->same)
        {
            /* the smoke, the glows: the texture is a shape only */
            w.env = GPU_ENV_MUL;
            if (w.nota) { w.textured = w.nota = w.filter = w.wu = w.wv = 0; w.tex = 0; }
            else w.texa = 1;
        }
    }
    sM.fogCol = w.fogCol;
    sM.bake = w.fog && (w.texa || !w.textured);
    if (sM.bake) { w.fog = 0; w.fogCol = 0; }
    if (w.nota || !w.textured) { if (ref && c->alpha >= ref) ref = 0; }
    w.ref = (uint8_t)ref;
    w.list = blend ? GPU_BLENDED : ref ? GPU_CUTOUT : GPU_OPAQUE;
    placed(&w);
    sM.far = w.place == GPU_BACK;
    sM.flat = !w.test && !w.write;
    sM.decal = w.decal;
    sM.needs = (w.fog ? GPU_FOGGED : 0) | (w.textured && w.env == GPU_ENV_MUL && !w.texa ? GPU_TINTED : 0) | (w.list != GPU_OPAQUE ? GPU_FAINT : 0) |
               (w.env == GPU_ENV_WATER ? GPU_OFFSET : 0);
    sM.m = mat_use(&w, &sM.mi);
}

/* what a vertex needs of the shader (GPU_FOGGED...) */
static inline unsigned needs_of(uint32_t col, uint32_t ofs)
{
    return ((ofs >> 24 ? GPU_FOGGED : 0) | ((col & 0xFFFFFF) != 0xFFFFFF ? GPU_TINTED : 0) | (col >> 24 != 255 ? GPU_FAINT : 0) | (ofs & 0xFFFFFF ? GPU_OFFSET : 0)) & sM.needs;
}

/* the run of triangles that more can be added to. Where the order is free, triangles that need less are kept from those that need more. */
static GpuRun *run_get(unsigned needs)
{
    GpuRun *r = sF->nrun ? &sF->run[sF->nrun - 1] : NULL;

    if (r && r->mat == sM.mi && r->phase == sPh.n && r->place == sM.m->place)
    {
        if (r->place != GPU_LOOSE) r->needs |= needs;
        if (r->needs == needs || r->place != GPU_LOOSE) return r;
    }
    if (sF->nrun >= GPU_MAX_RUNS) { gGfxDropped++; return NULL; }
    r = &sF->run[sF->nrun++];
    r->first = sF->ni;
    r->count = 0;
    r->mat = sM.mi;
    r->place = sM.m->place;
    r->phase = (uint8_t)sPh.n;
    r->needs = (uint8_t)needs;
    r->z = 2.0f;
    return r;
}

/* ================================================================================================ vertices */
#define VERTS 64
static float32x4_t sMtx[3][4], sClip[VERTS];
static int sMtxPersp[3], sCur, sBillboard, sBase;
static uint32_t sCol[VERTS];
static uint8_t sOut[VERTS], sPersp[VERTS];      /* sOut: outside the view's planes: 1 right, 2 top, 4 far, 16 left, 32 bottom, 64 behind the near one */
#define BEHIND 64

static void vertices(uint32_t w0, uint32_t w1)
{
    static const uint32_t bitsLo[4] = { 1, 2, 4, 0 }, bitsHi[4] = { 16, 32, 64, 0 };
    const uint8_t *s = (const uint8_t *)w1;
    const unsigned par = w0 >> 16 & 255;
    int n = (par >> 3 & 31) + 1, at = 0, i;
    const float32x4_t m0 = sMtx[sCur][0], m1 = sMtx[sCur][1], m2 = sMtx[sCur][2];
    const uint32x4_t lo = vld1q_u32(bitsLo), hi = vld1q_u32(bitsHi);
    float32x4_t m3 = sMtx[sCur][3];
    uint8_t persp = (uint8_t)sMtxPersp[sCur];

    if (s == NULL) return;
    if (par & G_VTX_APPEND) at = sBase;
    else sBase = n;
    if (sBillboard) { m3 = vaddq_f32(m3, sClip[0]); persp = sPersp[0]; }        /* offsets from the first vertex, the anchor */
    if (at + n > VERTS) n = VERTS - at;
    for (i = 0; i < n; i++, s += sizeof(Vertex))
    {
        const int16x4_t p = vreinterpret_s16_u8(vld1_u8(s));
        const float32x4_t v = vcvtq_f32_s32(vmovl_s16(p));
        const float32x4_t c = vmlaq_lane_f32(vmlaq_lane_f32(vmlaq_lane_f32(m3, m0, vget_low_f32(v), 0), m1, vget_low_f32(v), 1), m2, vget_high_f32(v), 0);
        const float32x4_t w = vdupq_lane_f32(vget_high_f32(c), 1);
        const uint32x4_t o = vorrq_u32(vandq_u32(vcgtq_f32(c, w), lo), vandq_u32(vcltq_f32(c, vnegq_f32(w)), hi));
        const uint32x2_t o2 = vorr_u32(vget_low_u32(o), vget_high_u32(o));

        sClip[at + i] = c;
        sOut[at + i] = (uint8_t)vget_lane_u32(vorr_u32(o2, vrev64_u32(o2)), 0);
        sPersp[at + i] = persp;
        memcpy(&sCol[at + i], s + 6, 4);
    }
}

static Place sAt;
static float32x4_t sAtMul, sAtAdd;      /* the same for all four of a vertex's coordinates */

static inline uint32_t fog_of(float32x4_t c, uint32_t col)
{
    float f;

    if (sM.fog == 2) return col >> 24;
    f = vgetq_lane_f32(c, 2) / vgetq_lane_f32(c, 3) * sFogMul + sFogOfs;
    return f <= 0.0f ? 0 : f >= 255.0f ? 255 : (uint32_t)f;
}

static inline unsigned vertex_put(float32x4_t c, float u, float v, uint32_t col, uint32_t ofs)
{
    const unsigned n = sF->nv;
    GpuVtx *o = &sF->v[n];
    const float w = vgetq_lane_f32(c, 3);
    float32x4_t p = vmlaq_n_f32(vmulq_f32(c, sAtMul), sAtAdd, w);

    if (sM.far) p = vsetq_lane_f32(w * 0.9999998f, p, 2);
    else if (sM.flat) p = vsetq_lane_f32(0.0f, p, 2);
    else
    {
        float z = vgetq_lane_f32(c, 2);

        if (sM.decal) z -= 0.012f;
        if (z > w) p = vsetq_lane_f32(w, p, 2);         /* (nothing is cut off at the far plane) */
        else if (sM.decal) p = vsetq_lane_f32(z, p, 2);
    }
    vst1q_f32(&o->x, p);
    o->u = u;
    o->v = v;
    o->col = col;
    o->ofs = ofs;
    if (LIKELY(n < GPU_MAX_VERTS - 1)) sF->nv = n + 1;
    else gGfxDropped++;
    return n;
}

/* so much of the fog's colour (0..255) on a vertex */
static inline void fogged(uint32_t *col, uint32_t *ofs, uint32_t f)
{
    if (!sM.bake) { *ofs |= f << 24; return; }
    if (f)
    {
        const uint32_t c = *col, g = sM.fogCol, i = 255 - f;
        uint32_t k, o = c & 0xFF000000u;

        for (k = 0; k < 24; k += 8) o |= ((c >> k & 255) * i + (g >> k & 255) * f + 127) / 255 << k;
        *col = o;
    }
}

/* a vertex colour through the combiner */
static inline void shade(uint32_t in, uint32_t *col, uint32_t *ofs)
{
    const Comb *c = sM.comb;

    if (c->pass || (sM.m->env == GPU_ENV_WATER && sM.m->textured)) *col = in;
    else if (c->constant) { *col = c->col; }
    else
    {
        const uint16x8_t b = vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(in)));
        const float32x4_t s = vmulq_n_f32(vcvtq_f32_u32(vmovl_u16(vget_low_u16(b))), 1.0f / 255.0f);
        const float32x4_t a = vdupq_lane_f32(vget_high_f32(s), 1);

        *col = to_bytes(vmlaq_f32(vmlaq_f32(c->c0[0], c->c2[0], a), s, vmlaq_f32(c->c1[0], c->c3[0], a)));
        if (!c->black && sM.m->textured)
        {
            *ofs = to_bytes(vmlaq_f32(vmlaq_f32(c->c0[1], c->c2[1], a), s, vmlaq_f32(c->c1[1], c->c3[1], a))) & 0xFFFFFFu;
            return;
        }
    }
    *ofs = sM.m->env == GPU_ENV_WATER && sM.m->textured ? c->ofs : 0;
}

/* ================================================================================================ triangles */
typedef struct Cut { float32x4_t c; float u, v; float32x4_t col, ofs; uint32_t raw; } Cut;

static inline float32x4_t from_bytes(uint32_t v) { return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(v)))))); }

/* a triangle that reaches behind the near plane (z = -w, and w = 1 for what has none): its part in front */
static void triangle_cut(const Cut *t)
{
    Cut p[2][8];
    int n = 3, at = 0, plane, i;
    unsigned id[8], needs = 0;
    uint32_t col[8], ofs[8];
    GpuRun *r;

    gGfxCut++;
    p[0][0] = t[0]; p[0][1] = t[1]; p[0][2] = t[2];
    for (plane = 0; plane < 2; plane++)
    {
        const Cut *a = p[at];
        Cut *o = p[at ^ 1];
        int m = 0;

        for (i = 0; i < n; i++)
        {
            const Cut *x = &a[i], *y = &a[(i + 1) % n];
            const float dx = plane ? vgetq_lane_f32(x->c, 3) - 1.0f : vgetq_lane_f32(x->c, 2) + vgetq_lane_f32(x->c, 3);
            const float dy = plane ? vgetq_lane_f32(y->c, 3) - 1.0f : vgetq_lane_f32(y->c, 2) + vgetq_lane_f32(y->c, 3);

            if (dx >= 0.0f) o[m++] = *x;
            if ((dx >= 0.0f) != (dy >= 0.0f))
            {
                const float k = dx / (dx - dy);

                o[m].c = vmlaq_n_f32(x->c, vsubq_f32(y->c, x->c), k);
                o[m].u = x->u + (y->u - x->u) * k;
                o[m].v = x->v + (y->v - x->v) * k;
                o[m].col = vmlaq_n_f32(x->col, vsubq_f32(y->col, x->col), k);
                o[m].ofs = vmlaq_n_f32(x->ofs, vsubq_f32(y->ofs, x->ofs), k);
                o[m].raw = x->raw;
                m++;
            }
        }
        if (m < 3) return;
        n = m;
        at ^= 1;
    }
    for (i = 0; i < n; i++)
    {
        const Cut *x = &p[at][i];

        col[i] = to_bytes(vmulq_n_f32(x->col, 1.0f / 255.0f));
        ofs[i] = to_bytes(vmulq_n_f32(x->ofs, 1.0f / 255.0f)) & 0xFFFFFFu;
        if (sM.fog) fogged(&col[i], &ofs[i], fog_of(x->c, x->raw));
        needs |= needs_of(col[i], ofs[i]);
    }
    if (sF->ni + 3 * 8 > GPU_MAX_IDX || sF->nv + 8 > GPU_MAX_VERTS || (r = run_get(needs)) == NULL) { gGfxDropped++; return; }
    for (i = 0; i < n; i++) id[i] = vertex_put(p[at][i].c, p[at][i].u, p[at][i].v, col[i], ofs[i]);
    for (i = 2; i < n; i++)
    {
        uint16_t *o = &sF->idx[sF->ni];

        o[0] = (uint16_t)id[0]; o[1] = (uint16_t)id[i - 1]; o[2] = (uint16_t)id[i];
        sF->ni += 3;
        r->count += 3;
    }
    r->z = -1.0f;                       /* it reaches the camera */
}

static void triangles(uint32_t w0, uint32_t w1)
{
    static uint32_t batch, done[VERTS], shaded[VERTS];
    static uint32_t key[VERTS], col[VERTS], ofs[VERTS];
    static uint16_t id[VERTS];
    static uint8_t need[VERTS];
    const Triangle *t = (const Triangle *)w1;
    const unsigned par = w0 >> 16 & 255;
    const int n = (int)(par >> 4) + 1, textured = par & 1;
    int i, k, mode, clear;
    float iu = 0.0f, iv = 0.0f, side;
    GpuRun *r = NULL;

    if (t == NULL) return;
    {
        const int persp = sPersp[t[0].vi0 & (VERTS - 1)];
        const float dx = sWideFrame && !persp ? space_shift() : 0.0f;

        mode = !sWideFrame ? GFX_WIDE_OFF : persp ? (sWideWorld ? GFX_WIDE_3D : GFX_WIDE_OFF) : space_mode();
        if (sDirty || sTexOn != textured || sM.mode != mode || sM.gen != sTexGen) { sTexOn = textured; material(textured, mode, 0); }
        if (sM.m == NULL) return;
        view_place(&sAt, mode, dx);
        {
            const float mul[4] = { sAt.ax, sAt.ay, 1.0f, 1.0f }, add[4] = { sAt.bx, sAt.by, 0.0f, 0.0f };

            sAtMul = vld1q_f32(mul);
            sAtAdd = vld1q_f32(add);
        }
    }
    if (sM.tex) { iu = sM.iu; iv = sM.iv; }
    side = sVpSx * sVpSy < 0.0f ? -1.0f : 1.0f;
    if (sGeo & G_CULL_FRONT) side = -side;              /* the mirrored tracks: every triangle is turned over */
    clear = sM.m->list == GPU_BLENDED && !sM.m->write;
    batch++;
    gGfxTris += n;
    for (i = 0; i < n; i++, t++)
    {
        const unsigned a = t->vi0 & (VERTS - 1), b = t->vi1 & (VERTS - 1), c = t->vi2 & (VERTS - 1), v[3] = { a, b, c };
        const unsigned any = sOut[a] | sOut[b] | sOut[c];
        const uint32_t *uv = (const uint32_t *)&t->uv0;
        uint16_t *o;

        if (sOut[a] & sOut[b] & sOut[c] & ~4u) { gGfxOff++; continue; }
        if (!(t->flags & BACKFACE_DRAW))
        {
            const float *p = (const float *)&sClip[a], *q = (const float *)&sClip[b], *s = (const float *)&sClip[c];
            const float d = p[0] * (q[1] * s[3] - s[1] * q[3]) - p[1] * (q[0] * s[3] - s[0] * q[3]) + p[3] * (q[0] * s[1] - s[0] * q[1]);

            if (d * side <= 0.0f) { gGfxAway++; continue; }
        }
        for (k = 0; k < 3; k++)
            if (shaded[v[k]] != batch)
            {
                shaded[v[k]] = batch;
                shade(sCol[v[k]], &col[v[k]], &ofs[v[k]]);
                if (sM.fog && !(sOut[v[k]] & BEHIND)) fogged(&col[v[k]], &ofs[v[k]], fog_of(sClip[v[k]], sCol[v[k]]));
                need[v[k]] = (uint8_t)needs_of(col[v[k]], ofs[v[k]]);
            }
        if (UNLIKELY(any & BEHIND))
        {
            Cut z[3];

            for (k = 0; k < 3; k++)
            {
                z[k].c = sClip[v[k]];
                z[k].u = (int16_t)uv[k] * iu;
                z[k].v = ((int32_t)uv[k] >> 16) * iv;
                z[k].col = from_bytes(col[v[k]]);
                z[k].ofs = from_bytes(ofs[v[k]]);
                z[k].raw = sCol[v[k]];
            }
            triangle_cut(z);
            r = NULL;
            continue;
        }
        if (clear && !(col[a] >> 24 | col[b] >> 24 | col[c] >> 24)) { gGfxOff++; continue; }    /* nothing of it is seen */
        {
            const unsigned needs = need[a] | need[b] | need[c];

            if ((r == NULL || (r->needs | needs) != r->needs || (r->place == GPU_LOOSE && r->needs != needs)) && (r = run_get(needs)) == NULL) return;
        }
        if (UNLIKELY(sF->ni + 3 > GPU_MAX_IDX)) { gGfxDropped++; return; }
        o = &sF->idx[sF->ni];
        for (k = 0; k < 3; k++)
        {
            const unsigned x = v[k];

            if (done[x] != batch || key[x] != uv[k])
            {
                done[x] = batch;
                key[x] = uv[k];
                id[x] = (uint16_t)vertex_put(sClip[x], (int16_t)uv[k] * iu, ((int32_t)uv[k] >> 16) * iv, col[x], ofs[x]);
            }
            o[k] = id[x];
        }
        if (r->count == 0) { const GpuVtx *z = &sF->v[o[0]]; r->z = z->z / z->w; }
        sF->ni += 3;
        r->count += 3;
    }
}

/* ================================================================================================ rectangles */
static int sDepthImage;                 /* the colour image is the depth buffer */

static void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, int flip, int textured)
{
    Place p;
    GpuRun *r;
    uint16_t *o;
    uint32_t col, ofs;
    unsigned n;
    float dx = 0.0f;
    int mode = GFX_WIDE_OFF;

    if (sWideFrame)
    {
        /* A rectangle across the whole of the N64's screen (a fill, a dimmed screen, the bars of a film) goes across the whole of this one, unless the
         * screen frames the world; so does one at either edge of a background. Its texture goes on at the same rate. */
        const int full = sWideWorld && x0 <= 0.0f && x1 >= SCREEN_W320 - 1.0f;

        mode = space_mode();
        dx = space_shift();
        if (dx == 0.0f && mode != GFX_WIDE_COVER && (full || sSpace == G_DKR_SPACE_WIDE))
        {
            const float du = (u1 - u0) / (x1 - x0), dv = (v1 - v0) / (x1 - x0), a = x0, b = x1;

            if (a <= 0.0f) { x0 = GFX_WIDE_X0; if (flip) v0 += (x0 - a) * dv; else u0 += (x0 - a) * du; }
            if (b >= SCREEN_W320 - 1.0f) { x1 = GFX_WIDE_X1; if (flip) v1 += (x1 - b) * dv; else u1 += (x1 - b) * du; }
            mode = GFX_WIDE_2D;
        }
    }
    if (!textured && sF->nrun == 0 && sF->ni == 0)
    {
        /* the background, before anything else, over all of the screen: what the picture is cleared to, not a layer of pixels */
        const int fill = (sModeH & (3 << G_MDSFT_CYCLETYPE)) == G_CYC_FILL;
        const Comb *c = comb_of();
        const uint32_t v = fill ? sFillCol : c->col;
        int16_t sc[4];
        int k;

        pixel_place(&p, mode, dx);
        if (scissor(mode, 1, sc) && sc[0] == 0 && sc[1] == 0 && sc[2] == sW && sc[3] == sH && x0 * p.ax + p.bx <= -0.999f && x1 * p.ax + p.bx >= 0.99f &&
            y0 * p.ay + p.by >= 0.999f && y1 * p.ay + p.by <= -0.99f && (fill || (c->constant && v >> 24 == 255)))
        {
            for (k = 0; k < 3; k++) sF->bg[k] = (float)(v >> (8 * k) & 255) / 255.0f;
            return;
        }
    }
    material(textured, mode, 1);
    sDirty = 1;                         /* (triangles make their own again) */
    if (sM.m == NULL) return;
    if (!textured && (sModeH & (3 << G_MDSFT_CYCLETYPE)) == G_CYC_FILL) { col = sFillCol | 0xFF000000u; ofs = 0; }
    else shade(0xFFFFFFFFu, &col, &ofs);
    if (sM.m->list == GPU_BLENDED && col >> 24 == 0) return;                                /* nothing of it is seen */
    if (sF->ni + 6 > GPU_MAX_IDX || sF->nv + 4 > GPU_MAX_VERTS || (r = run_get(needs_of(col, ofs))) == NULL) { gGfxDropped++; return; }
    pixel_place(&p, mode, dx);
    {
        const float mul[4] = { p.ax, p.ay, 1.0f, 1.0f }, add[4] = { p.bx, p.by, 0.0f, 0.0f };
        const float a[4] = { x0, y0, 0, 1 }, b[4] = { x1, y0, 0, 1 }, c[4] = { x0, y1, 0, 1 }, d[4] = { x1, y1, 0, 1 };

        sAtMul = vld1q_f32(mul);
        sAtAdd = vld1q_f32(add);
        n = vertex_put(vld1q_f32(a), u0, v0, col, ofs);
        if (flip) { vertex_put(vld1q_f32(b), u0, v1, col, ofs); vertex_put(vld1q_f32(c), u1, v0, col, ofs); }
        else { vertex_put(vld1q_f32(b), u1, v0, col, ofs); vertex_put(vld1q_f32(c), u0, v1, col, ofs); }
        vertex_put(vld1q_f32(d), u1, v1, col, ofs);
    }
    o = &sF->idx[sF->ni];
    o[0] = (uint16_t)n; o[1] = (uint16_t)(n + 1); o[2] = (uint16_t)(n + 2); o[3] = (uint16_t)(n + 1); o[4] = (uint16_t)(n + 2); o[5] = (uint16_t)(n + 3);
    sF->ni += 6;
    r->count += 6;
}

static void texrect(uint32_t w0, uint32_t w1, uint32_t w2, uint32_t w3, int flip)
{
    const Tile *t = &sTile[0];
    const float x0 = (w1 >> 12 & 0xFFF) * 0.25f, y0 = (w1 & 0xFFF) * 0.25f;
    float x1 = (w0 >> 12 & 0xFFF) * 0.25f, y1 = (w0 & 0xFFF) * 0.25f;
    float s0 = (int16_t)(w2 >> 16) / 32.0f - t->uls * 0.25f, t0 = (int16_t)w2 / 32.0f - t->ult * 0.25f, s1, t1;
    float ds = (int16_t)(w3 >> 16) / 1024.0f, dt = (int16_t)w3 / 1024.0f;

    /* (one that begins left of or above the screen wraps round to near 1024: nothing, as on the N64) */
    if (x1 <= x0 || y1 <= y0 || t->w == 0 || t->h == 0) return;
    if (flip) { s1 = s0 + (y1 - y0) * ds; t1 = t0 + (x1 - x0) * dt; }
    else { s1 = s0 + (x1 - x0) * ds; t1 = t0 + (y1 - y0) * dt; }
    quad(x0, y0, x1, y1, s0 / t->w, t0 / t->h, s1 / t->w, t1 / t->h, flip, 1);
}

static void fillrect(uint32_t w0, uint32_t w1)
{
    float x0 = (w1 >> 12 & 0xFFF) * 0.25f, y0 = (w1 & 0xFFF) * 0.25f, x1 = (w0 >> 12 & 0xFFF) * 0.25f, y1 = (w0 & 0xFFF) * 0.25f;

    if (sDepthImage) return;            /* the depth buffer: cleared with the picture */
    if ((sModeH & (3 << G_MDSFT_CYCLETYPE)) == G_CYC_FILL) { x1 += 1.0f; y1 += 1.0f; }      /* (its last corner is in it) */
    if (x1 <= x0 || y1 <= y0) return;
    quad(x0, y0, x1, y1, 0, 0, 0, 0, 0, 0);
}

/* ================================================================================================ the list */
static inline uint32_t rgba(uint32_t w) { return __builtin_bswap32(w); }

static void run_list(const Gfx *g, int count, int depth)
{
    int i;

    if (g == NULL || depth > 16) return;
    for (i = 0; count == 0 || i < count; i++)
    {
        const uint32_t w0 = g[i].words.w0, w1 = g[i].words.w1;

        switch (w0 >> 24)
        {
            case G_VTX: vertices(w0, w1); break;
            case G_TRIN: triangles(w0, w1); break;
            case G_MTX:
            {
                const int m = w0 >> 22 & 3;

                if (w1 != 0 && m < 3)
                {
                    const float *f = (const float *)w1;

                    sMtx[m][0] = vld1q_f32(f); sMtx[m][1] = vld1q_f32(f + 4); sMtx[m][2] = vld1q_f32(f + 8); sMtx[m][3] = vld1q_f32(f + 12);
                    sMtxPersp[m] = f[3] != 0.0f || f[7] != 0.0f || f[11] != 0.0f;
                    sCur = m;
                }
                break;
            }
            case (u8)G_MOVEWORD:
                switch (w0 & 255)
                {
                    case G_MW_MVPMATRIX: sCur = w1 >> 6 & 3; if (sCur > 2) sCur = 2; break;
                    case G_MW_BILLBOARD: sBillboard = w1 != 0; break;
                    case G_MW_DKR_DRAW_SPACE: sSpace = w1 & 255; sSpaceShift = (int16_t)(w1 >> 16) * 0.25f; sDirty = 1; break;
                    case G_MW_FOG: sFogMul = (int16_t)(w1 >> 16); sFogOfs = (int16_t)w1; break;
                }
                break;
            case G_MOVEMEM:
                if ((w0 >> 16 & 255) == G_MV_VIEWPORT && w1 != 0)
                {
                    const Vp *vp = (const Vp *)w1;
                    float w, h;

                    sVpSx = vp->vp.vscale[0] / 4.0f; sVpSy = vp->vp.vscale[1] / 4.0f;
                    sVpTx = vp->vp.vtrans[0] / 4.0f; sVpTy = vp->vp.vtrans[1] / 4.0f;
                    w = fabsf(sVpSx);
                    h = fabsf(sVpSy);
                    sVpClip[0] = sVpTx - w; sVpClip[2] = sVpTx + w; sVpClip[1] = sVpTy - h; sVpClip[3] = sVpTy + h;
                    sDirty = 1;
                }
                break;
            case G_DL:
                run_list((const Gfx *)w1, 0, depth + 1);
                if ((w0 >> 16 & 255) == G_DL_NOPUSH) return;
                break;
            case G_DMADL: run_list((const Gfx *)w1, w0 >> 16 & 255, depth + 1); break;
            case (u8)G_SETTIMG: sTimg = w1; break;
            case (u8)G_SETCIMG: sDepthImage = w1 >> 24 == SEGMENT_ZBUFFER; break;
            case (u8)G_SETTILE:
            {
                const unsigned n = w1 >> 24 & 7;

                if (n == G_TX_LOADTILE) sLoadTmem = w0 & 0x1FF;
                else if (n < 2)
                {
                    Tile *t = &sTile[n];
                    const unsigned cs = w1 >> 8 & 3, ct = w1 >> 18 & 3;

                    t->fmt = w0 >> 21 & 7; t->siz = w0 >> 19 & 3; t->pal = w1 >> 20 & 15; t->tmem = w0 & 0x1FF;
                    t->wu = cs & 2 ? 2 : cs; t->wv = ct & 2 ? 2 : ct;
                    t->repeat = !(cs & 2) || !(ct & 2);
                    sDirty = 1;
                }
                break;
            }
            case (u8)G_SETTILESIZE:
            {
                const unsigned n = w1 >> 24 & 7;

                if (n < 2)
                {
                    Tile *t = &sTile[n];

                    t->uls = w0 >> 12 & 0xFFF; t->ult = w0 & 0xFFF;
                    t->w = (uint16_t)((((w1 >> 12 & 0xFFF) - t->uls) >> 2) + 1); t->h = (uint16_t)((((w1 & 0xFFF) - t->ult) >> 2) + 1);
                    sDirty = 1;
                }
                break;
            }
            case (u8)G_LOADBLOCK:
            case (u8)G_LOADTILE:
                if (sLoad[(sLoadAt - 1) & 3].tmem == sLoadTmem) sLoadAt--;              /* over the last one */
                sLoad[sLoadAt & 3].addr = sTimg;
                sLoad[sLoadAt & 3].tmem = (uint16_t)sLoadTmem;
                sLoad[sLoadAt & 3].swapped = w0 >> 24 == (u8)G_LOADBLOCK && (w1 & 0xFFF) == 0;
                sLoadAt++;
                sDirty = 1;
                break;
            case (u8)G_LOADTLUT: sTlut = sTimg; sDirty = 1; break;
            case (u8)G_TEXRECT:
            case (u8)G_TEXRECTFLIP:
                if (count != 0 && i + 2 >= count) return;
                texrect(w0, w1, g[i + 1].words.w1, g[i + 2].words.w1, w0 >> 24 == (u8)G_TEXRECTFLIP);
                i += 2;
                break;
            case (u8)G_FILLRECT: fillrect(w0, w1); break;
            case (u8)G_SETSCISSOR:      /* (its last corner is in it) */
                sScis[0] = (w0 >> 12 & 0xFFF) * 0.25f; sScis[1] = (w0 & 0xFFF) * 0.25f;
                sScis[2] = (w1 >> 12 & 0xFFF) * 0.25f + 1.0f; sScis[3] = (w1 & 0xFFF) * 0.25f + 1.0f;
                sDirty = 1;
                break;
            case (u8)G_SETGEOMETRYMODE: if ((sGeo | w1) != sGeo) { sGeo |= w1; sDirty = 1; } break;
            case (u8)G_CLEARGEOMETRYMODE: if (sGeo & w1) { sGeo &= ~w1; sDirty = 1; } break;
            case (u8)G_SETCOMBINE: if (sCc0 != w0 || sCc1 != w1) { sCc0 = w0; sCc1 = w1; sDirty = 1; } break;
            case (u8)G_SETPRIMCOLOR: if (sPrim != rgba(w1)) { sPrim = rgba(w1); sDirty = 1; } break;
            case (u8)G_SETENVCOLOR: if (sEnv != rgba(w1)) { sEnv = rgba(w1); sDirty = 1; } break;
            case (u8)G_SETFOGCOLOR: if (sFogCol != rgba(w1)) { sFogCol = rgba(w1); sDirty = 1; } break;
            case (u8)G_SETBLENDCOLOR: if (sBlendCol != rgba(w1)) { sBlendCol = rgba(w1); sDirty = 1; } break;
            case (u8)G_SETFILLCOLOR:
            {
                const unsigned r = w1 >> 11 & 31, gr = w1 >> 6 & 31, b = w1 >> 1 & 31;

                sFillCol = (r << 3 | r >> 2) | (gr << 3 | gr >> 2) << 8 | (b << 3 | b >> 2) << 16 | 0xFF000000u;
                break;
            }
            case (u8)G_SETOTHERMODE_H:
            case (u8)G_SETOTHERMODE_L:
            {
                const unsigned at = w0 >> 8 & 255, n = w0 & 255;
                const uint32_t mask = n >= 32 ? 0xFFFFFFFFu : ((1u << n) - 1) << at;

                if (w0 >> 24 == (u8)G_SETOTHERMODE_H) sModeH = (sModeH & ~mask) | (w1 & mask);
                else sModeL = (sModeL & ~mask) | (w1 & mask);
                sDirty = 1;
                break;
            }
            case (u8)G_RDPSETOTHERMODE:
                if (sModeH != (w0 & 0xFFFFFF) || sModeL != w1) { sModeH = w0 & 0xFFFFFF; sModeL = w1; sDirty = 1; }
                break;
            case (u8)G_ENDDL: return;
            default: break;
        }
    }
}

/* ================================================================================================ a picture */
s32 dkr_menu_update(void);
void dkr_menu_draw(void);
void arm_frame_done(void);

static void draw_task(void *begin, void *end)
{
    static const float whole[4] = { 0.0f, 0.0f, SCREEN_W320, SCREEN_H240 };

    gpu_frame_wait();
    sF = gpu_frame_get();
    sPic++;
    tex_gone();
    sF->bg[0] = sF->bg[1] = sF->bg[2] = 0.0f;
    memset(&sPh, 0, sizeof(sPh));
    sAreas = 0;
    sCur = sBillboard = sBase = sDepthImage = 0;
    memset(sTile, 0, sizeof(sTile));
    memset(sLoad, 0, sizeof(sLoad));
    sLoadAt = 1;
    sTimg = sTlut = 0;
    sModeL = 0;
    sGeo = G_SHADE | G_SHADING_SMOOTH | G_ZBUFFER;
    sSpace = G_DKR_SPACE_SAFE;
    memcpy(sScis, whole, sizeof(whole));
    memcpy(sVpClip, whole, sizeof(whole));
    sDirty = 1;
    run_list((const Gfx *)begin, (const Gfx *)end - (const Gfx *)begin, 0);
    dkr_menu_draw();
    upload(0, 0, 0, 0, 0, NULL);
    gpu_frame_put(sF);
    sF = NULL;
    arm_frame_done();
}

/* One picture's display list, from src/rcp_dkr.c. While the port's menu is open the game waits here, and the same list is drawn again under it. */
void pc_gfx_task_submit(void *begin, void *end)
{
    extern int arm_menu_beat(void);

    sWideFrame = dkr_widescreen();
    sWideWorld = dkr_widescreen_world();
    draw_task(begin, end);
    while (dkr_menu_update())
    {
        arm_menu_beat();
        sWideFrame = dkr_widescreen();
        draw_task(begin, end);
    }
}

/* ================================================================================================ dkr_gfx.h, as far as the port's menu needs it */
void gfx_init(void)
{
    gpu_screen(&sW, &sH);
    sScreenWide = sH > 0 && (float)sW / (float)sH > 1.5f;
    sScale = sScreenWide ? (float)sH / SCREEN_H240 : (float)sW / SCREEN_W320;
    sLeft = (sW - SCREEN_W320 * sScale) * 0.5f;
}

int gfx_display_wide(void) { return sScreenWide; }

void gfx_display_map(float *sx, float *sy, float *left, float *top)
{
    *sx = sScale;
    *sy = (float)sH / SCREEN_H240;
    *left = sLeft;
    *top = 0.0f;
}

static struct { int32_t gpu; } sMenuTex[8];
static int sMenuTexN, sMenuBound, sMenuPoint;

unsigned int gfx_create_texture(const void *p, int w, int h, int cmS, int cmT)
{
    void *d;

    if (sMenuTexN == 7 || (d = malloc(w * h * 4)) == NULL) return 0;
    memcpy(d, p, w * h * 4);
    sMenuTex[++sMenuTexN].gpu = tex_number();
    upload(sMenuTex[sMenuTexN].gpu, w, h, GL_RGBA, GL_UNSIGNED_BYTE, d);
    return sMenuTexN;
}
void gfx_delete_texture(unsigned int h) {}
void gfx_bind_texture(unsigned int h) { sMenuBound = h; }
void gfx_set_texture_filter(int point) { sMenuPoint = point; }
void gfx_set_fog(int on, const unsigned char c[4]) {}
void gfx_set_texenv_modulate(void) {}
void gfx_set_depth_test(int on) {}
void gfx_set_depth_write(int on) {}
void gfx_set_depth_offset(int on) {}
void gfx_set_alpha_test(float ref) {}
void gfx_set_wide(int mode) {}
void pc_gfx_overlay_begin(void) {}

void gfx_draw_tris(const GfxTriVert *v, int n)
{
    static const Comb plain = { .pass = 1, .black = 1 };
    GpuMat w;
    Place p;
    GpuRun *r;
    int i;

    memset(&w, 0, sizeof(w));
    w.sc[2] = (int16_t)sW;
    w.sc[3] = (int16_t)sH;
    w.list = GPU_BLENDED;
    if (sMenuBound) { w.textured = 1; w.tex = sMenuTex[sMenuBound].gpu; w.wu = w.wv = 2; w.filter = !sMenuPoint; }
    placed(&w);
    sM.comb = &plain;
    sM.far = w.place == GPU_BACK;
    sM.flat = 1;
    sM.decal = 0;
    sM.m = mat_use(&w, &sM.mi);
    sDirty = 1;
    if (sM.m == NULL || sF->nv + n > GPU_MAX_VERTS || sF->ni + n > GPU_MAX_IDX || (r = run_get(GPU_TINTED | GPU_FAINT)) == NULL) return;
    pixel_place(&p, GFX_WIDE_OFF, 0.0f);
    {
        const float mul[4] = { p.ax, p.ay, 1.0f, 1.0f }, add[4] = { p.bx, p.by, 0.0f, 0.0f };

        sAtMul = vld1q_f32(mul);
        sAtAdd = vld1q_f32(add);
    }
    for (i = 0; i < n; i++)
    {
        const float c[4] = { v[i].x, v[i].y, 0.0f, 1.0f };

        sF->idx[sF->ni++] = (uint16_t)vertex_put(vld1q_f32(c), v[i].u, v[i].v, v[i].r | v[i].g << 8 | v[i].b << 16 | (uint32_t)v[i].a << 24, 0);
    }
    r->count += n;
}
