/* audio_arm.h -- the N64's audio "command list" on the console: there is none. Where the synthesizer (libultra/src/audio) would write a command for the signal
 * processor, the console does what it says at once (audio_arm.c). Included by include/PR/abi.h in place of its macros. */
#ifndef AUDIO_ARM_H
#define AUDIO_ARM_H
void au_buffer(unsigned flags, unsigned in, unsigned out, unsigned count);
void au_volume(unsigned flags, int v, unsigned t, unsigned r);
void au_clear(unsigned at, unsigned count);
void au_move(unsigned from, unsigned to, unsigned count);
void au_load(const void *from);
void au_save(void *to);
void au_book(unsigned count, const void *book);
void au_loop(const void *state);
void au_adpcm(unsigned flags, void *state);
void au_resample(unsigned flags, unsigned pitch, void *state);
void au_envelope(unsigned flags, void *state);
void au_mix(int gain, unsigned in, unsigned out);
void au_interleave(unsigned left, unsigned right);
void au_lowpass(unsigned flags, int gain, void *state);

#define aSegment(pkt, s, b) ((void)(pkt))
#define aSetBuffer(pkt, f, i, o, c) ((void)(pkt), au_buffer(f, (i) & 0xFFFF, (o) & 0xFFFF, (c) & 0xFFFF))
#define aSetVolume(pkt, f, v, t, r) ((void)(pkt), au_volume((f) & 0xFF, v, (t) & 0xFFFF, (r) & 0xFFFF))
#define aClearBuffer(pkt, d, c) ((void)(pkt), au_clear(d, c))
#define aDMEMMove(pkt, i, o, c) ((void)(pkt), au_move(i, (o) & 0xFFFF, (c) & 0xFFFF))
#define aLoadBuffer(pkt, s) ((void)(pkt), au_load((const void *)(s)))
#define aSaveBuffer(pkt, s) ((void)(pkt), au_save((void *)(s)))
#define aLoadADPCM(pkt, c, d) ((void)(pkt), au_book(c, (const void *)(d)))
#define aSetLoop(pkt, a) ((void)(pkt), au_loop((const void *)(a)))
#define aADPCMdec(pkt, f, s) ((void)(pkt), au_adpcm(f, (void *)(s)))
#define aResample(pkt, f, p, s) ((void)(pkt), au_resample(f, (p) & 0xFFFF, (void *)(s)))
#define aEnvMixer(pkt, f, s) ((void)(pkt), au_envelope(f, (void *)(s)))
#define aMix(pkt, f, g, i, o) ((void)(pkt), au_mix((short)(g), (i) & 0xFFFF, (o) & 0xFFFF))
#define aInterleave(pkt, l, r) ((void)(pkt), au_interleave(l, r))
#define aPoleFilter(pkt, f, g, s) ((void)(pkt), au_lowpass(f, (short)(g), (void *)(s)))
#endif
