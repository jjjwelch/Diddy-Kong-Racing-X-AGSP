/* audiotest.c -- the console's sound functions (Platform/arm/audio_arm.c) against the Linux port's interpreter of the same commands (linux/audio_hle.c), sample
 * for sample, on made-up voices: pitches, books, envelopes, loops, reverb. Built and run (qemu-arm) by tools/arm/test/audiotest.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "audio_arm.h"
void pc_audio_hle_run(void*, int, void*, int);
typedef struct { uint32_t a, b; } Cmd;
static Cmd L[8192]; static int n;
#define W(op, x, y) (L[n].a = (uint32_t)(op) << 24 | ((uint32_t)(x) & 0xFFFFFF), L[n].b = (uint32_t)(y), n++)
static int bad, checks;
static uint32_t rng = 1; static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng >> 8; }
typedef struct { short adpcm[16], rs[16], env[40], pole[4]; } St;
static St A[24], B[24]; static uint8_t rom[24][4096]; static short book[24][128], loop[16];
static short outA[320], outB[320]; static short dly[2][4096];
static void buf(int f, int i, int o, int c) { au_buffer(f, i, o, c); W(8, f << 16 | (i & 0xFFFF), (uint32_t)o << 16 | (c & 0xFFFF)); }
static void vol(int f, int v, int t, int r) { au_volume(f, (short)v, t & 0xFFFF, r & 0xFFFF); W(9, f << 16 | (v & 0xFFFF), (uint32_t)(t & 0xFFFF) << 16 | (r & 0xFFFF)); }
static void clr(int a, int c) { au_clear(a, c); W(2, a, c); }
static void mix(int g, int i, int o) { au_mix((short)g, i, o); W(12, g & 0xFFFF, (uint32_t)i << 16 | o); }
#define P(x) ((uint32_t)(uintptr_t)(x))
int main(int argc, char** argv) {
    int rounds = argc > 1 ? atoi(argv[1]) : 3000, r, v, i;
    for (v = 0; v < 24; v++) { for (i = 0; i < 4096; i++) rom[v][i] = rnd(); for (i = 0; i < 4096; i += 9) rom[v][i] = (rnd() % 13) << 4 | rnd() % 8; for (i = 0; i < 128; i++) book[v][i] = (short)(rnd() % 4096 - 2048) * (v % 3 ? 1 : 2); }
    for (i = 0; i < 16; i++) loop[i] = rnd();
    struct timespec t0, t1; double tn = 0, th = 0;
    for (r = 0; r < rounds; r++) {
        int first = r % 50 == 0, cnt = 160 - 16 * (r % 5 == 4); n = 0;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        clr(1088, cnt * 2); clr(1408, cnt * 2); clr(1728, cnt * 2); clr(2048, cnt * 2);
        for (v = 0; v < 24; v++) {
            int pitch = 0x1000 + rnd() % 0xEFFF, need = (int)((long long)cnt * pitch >> 15), fr = (need + 31) / 16, off = rnd() % 200 * 9, al = rnd() & 7, nb = fr * 9 + al;
            buf(0, 0, 0, nb + 8 - (nb & 7)); au_load(rom[v] + off); W(4, 0, P(rom[v] + off));
            au_book(256, book[v]); W(11, 256, P(book[v]));
            int lp = rnd() % 20 == 0; if (lp) { au_loop(loop); W(15, 0, P(loop)); }
            buf(0, 0, 320, fr * 32 > 640 ? 640 : fr * 32); au_adpcm(first ? 1 : lp ? 2 : 0, A[v].adpcm); W(1, (first ? 1 : lp ? 2 : 0) << 16, P(B[v].adpcm));
            buf(0, 320 + 2 * (rnd() % 16), 0, cnt * 2); au_resample(first, pitch, A[v].rs); W(5, first << 16 | pitch, P(B[v].rs));
            int in = 0, left = cnt;
            while (left > 0) {
                int c = rnd() % 4 ? left : (1 + rnd() % (left / 16)) * 16, init = first || rnd() % 6 == 0;
                buf(0, in * 2, 1088 + in * 2, c * 2); buf(8, 1408 + in * 2, 1728 + in * 2, 2048 + in * 2);
                if (init) {
                    vol(4 | 2, rnd() % 32768, 0, 0); vol(4, rnd() % 32768, 0, 0);
                    int z = rnd() % 5; uint32_t a = z == 0 ? 0 : z == 1 ? 0x7FFFFFFF : z == 2 ? 0x80000000u : rnd() % 0x400000, b = z == 0 ? 0 : (uint32_t)-(int)(rnd() % 0x4000000);
                    vol(2, rnd() % 32768, a >> 16, a); vol(0, rnd() % 32768, b >> 16, b); vol(8, rnd() % 32768, 0, rnd() % 32768); }
                au_envelope((init ? 1 : 0) | 8, A[v].env); W(3, ((init ? 1 : 0) | 8) << 16, P(B[v].env));
                in += c; left -= c; }
        }
        buf(0, 0, 0, cnt * 2); mix(0xda83, 1728, 1728); mix(0x5a82, 2048, 1728);
        buf(0, 0, 1728, cnt * 2); au_book(32, book[0]); W(11, 32, P(book[0])); buf(0, 1728, 1728, cnt * 2); au_lowpass(first, 9000, A[0].pole); W(14, first << 16 | 9000, P(B[0].pole));
        buf(0, 0, 0, cnt * 2); mix(0x7fff, 1728, 1088); mix(0x7fff, 2048, 1408); au_interleave(1088, 1408); W(13, 0, 1088u << 16 | 1408);
        buf(0, 0, 0, cnt * 4); au_save(outA); W(6, 0, P(outB));
        clock_gettime(CLOCK_MONOTONIC, &t1); tn += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6; t0 = t1;
        pc_audio_hle_run(L, n, 0, 0);
        clock_gettime(CLOCK_MONOTONIC, &t1); th += (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
        for (i = 0; i < cnt * 2; i++) { checks++; if (outA[i] != outB[i]) { if (bad++ < 5) printf("round %d sample %d: %d, not %d\n", r, i, outA[i], outB[i]); } }
        for (v = 0; v < 24; v++) if (memcmp(A[v].adpcm, B[v].adpcm, 32) || memcmp(A[v].rs, B[v].rs, 10)) { if (bad++ < 5) printf("round %d voice %d: state\n", r, v); }
    }
    printf("%d samples compared, %d wrong; %.0f ms here, %.0f ms there\n", checks, bad, tn, th);
    return bad != 0;
}
