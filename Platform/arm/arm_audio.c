/* arm_audio.c -- the game's sound to the console's (ALSA). The game's audio manager makes it on the game's thread, a little ahead (Platform/xbox/dkr_audio.c); a
 * thread here takes it, brings it from the game's 22050 Hz to the device's 48000, and waits for the device. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "arm.h"
#include "dkr_host.h"

#define PACKET 256              /* frames taken at a time: 11.6 ms */
typedef struct snd_pcm snd_pcm_t;
static int (*p_open)(snd_pcm_t **, const char *, int, int);
static int (*p_set_params)(snd_pcm_t *, int, int, unsigned, unsigned, int, unsigned);
static long (*p_writei)(snd_pcm_t *, const void *, unsigned long);
static int (*p_recover)(snd_pcm_t *, int, int);
static snd_pcm_t *sPcm;
static int sRate, sAhead;
static unsigned sLatency;
volatile int gArmGaps;          /* times there was nothing to play */

int host_audio_queued(void) { return 0; }
int arm_audio_ahead(void) { return sAhead; }

static int pcm_open(void)
{
    static const char *const names[] = { "default", "plughw:0,0", "hw:0,0" };
    static int16_t quiet[2048];
    static void *lib;
    unsigned i;

    if (!lib)
    {
        lib = dlopen("libasound.so.2", RTLD_NOW);
        if (!lib) lib = dlopen("libasound.so", RTLD_NOW);
        if (!lib) return -1;
        *(void **)&p_open = dlsym(lib, "snd_pcm_open");
        *(void **)&p_set_params = dlsym(lib, "snd_pcm_set_params");
        *(void **)&p_writei = dlsym(lib, "snd_pcm_writei");
        *(void **)&p_recover = dlsym(lib, "snd_pcm_recover");
    }
    if (!p_open || !p_set_params || !p_writei || !p_recover) return -1;
    for (i = 0; i < 3; i++)
    {
        snd_pcm_t *h = NULL;

        if (p_open(&h, names[i], 0, 0) < 0 || h == NULL) { arm_log("audio: cannot open \"%s\"\n", names[i]); continue; }
        if (p_set_params(h, 2 /* S16_LE */, 3 /* interleaved */, 2, (unsigned)sRate, 1, sLatency) < 0) { arm_log("audio: \"%s\" refused %d Hz stereo\n", names[i], sRate); continue; }
        sPcm = h;
        p_writei(h, quiet, 1024);
        arm_log("audio: opened \"%s\" at %d Hz, %u ms ahead (the game makes %d Hz)\n", names[i], sRate, sLatency / 1000, DKR_AUDIO_RATE);
        return 0;
    }
    return -1;
}

/* from one rate to the other along a cubic through the four samples around the place */
static long stretch(const int16_t *in, long n, int16_t *out)
{
    static int16_t h[(PACKET + 4) * 2];
    static uint32_t at;         /* 16.16, from h[1] on */
    const uint32_t step = (uint32_t)(((uint64_t)DKR_AUDIO_RATE << 16) / (unsigned)sRate);
    long k = 0;
    int c;

    memcpy(h + 6, in, (size_t)n * 4);           /* h[0..2]: the last three of before */
    for (; (long)(at >> 16) < n; at += step, k++)
    {
        const int16_t *p = &h[(at >> 16) * 2];
        const float t = (float)(at & 0xFFFF) * (1.0f / 65536.0f);

        for (c = 0; c < 2; c++)
        {
            const float a = p[c], b = p[c + 2], d = p[c + 4], e = p[c + 6];
            const float v = b + 0.5f * t * (d - a + t * (2.0f * a - 5.0f * b + 4.0f * d - e + t * (3.0f * (b - d) + e - a)));

            out[k * 2 + c] = (int16_t)(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v);
        }
    }
    at -= (uint32_t)n << 16;
    memmove(h, h + n * 2, 12);
    return k;
}

static void *audio_thread(void *arg)
{
    static int16_t in[PACKET * 2], out[PACKET * 2 * 9 + 64];
    uint64_t next = 0;
    const int boost = arm_cfg_int("audioprio", -10);
    int running = 0;

    if (boost) setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), boost);
    for (;;)
    {
        long n, r;
        int have;

        if (!sPcm)
        {
            struct timespec ts = { 0, (long)(PACKET * 1000000000ll / DKR_AUDIO_RATE) };
            const uint64_t now = arm_now_ms();

            if (now >= next) { next = now + 1000; pcm_open(); }
            if (!sPcm) { dkr_audio_render(in, PACKET); nanosleep(&ts, NULL); continue; }
        }
        /* after a gap: not before there is some of it ready again, or it would break up at every packet */
        if (!running) running = dkr_audio_waiting() >= sAhead / 2;
        if (running) { have = dkr_audio_render(in, PACKET); if (have < PACKET) { running = 0; gArmGaps++; } }
        else memset(in, 0, sizeof(in));
        n = stretch(in, PACKET, out);
        r = p_writei(sPcm, out, (unsigned long)n);
        if (r < 0)
        {
            p_recover(sPcm, (int)r, 1);
            r = p_writei(sPcm, out, (unsigned long)n);
            if (r < 0) p_recover(sPcm, (int)r, 1);
        }
    }
    return NULL;
}

int arm_audio_init(void)
{
    pthread_t th;
    int k;

    sRate = arm_cfg_int("audiorate", 48000);
    if (sRate < DKR_AUDIO_RATE || sRate > 192000) sRate = 48000;
    sLatency = (unsigned)arm_cfg_int("audiolatency", 60) * 1000;
    sAhead = arm_cfg_int("audioahead", 60) * DKR_AUDIO_RATE / 1000;
    for (k = 0; k < 3 && pcm_open() != 0; k++) usleep(100000);
    if (!sPcm) arm_log("audio: no ALSA device, trying again while the game runs\n");
    if (pthread_create(&th, NULL, audio_thread, NULL) != 0) return -1;
    pthread_detach(th);
    return 0;
}
