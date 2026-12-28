/* gpu_arm.h -- the console's renderer. The game's display lists describe a picture into a GpuFrame (gfx_arm.c, on the game's thread): vertices in clip
 * space, each once, the triangles that use them, and what each is drawn with. gpu_draw_arm.c draws it with OpenGL ES 2 and shows it, on a thread of its
 * own. */
#ifndef GPU_ARM_H
#define GPU_ARM_H
#include <stddef.h>
#include <stdint.h>

typedef struct GpuVtx {
    float x, y, z, w;                   /* clip space */
    float u, v;
    uint32_t col, ofs;                  /* bytes r g b a: what a white texel gives; what a black one does, and in its a how much of the fog's colour is */
} GpuVtx;                               /* 32 bytes, sent as they are */

enum { GPU_OPAQUE, GPU_CUTOUT, GPU_BLENDED };
/* where a run of triangles goes among the others of its phase */
enum {
    GPU_LOOSE,                          /* anywhere: nearer wins, depth written, nothing blended. Drawn first, by material, near ones first */
    GPU_BACK,                           /* the backdrop: drawn where nothing else is, after the loose ones, in order */
    GPU_ORDER                           /* in its order, after both */
};
enum {
    GPU_ENV_MUL,                        /* col * texel */
    GPU_ENV_LERP,                       /* from ofs to col by the texel */
    GPU_ENV_TWO,                        /* the texel is the two textures' mix, by k */
    GPU_ENV_WATER                       /* the two textures mixed by col, times k, and ofs */
};

/* what triangles are drawn with */
typedef struct GpuMat {
    uint8_t list, place;
    uint8_t test, write, decal;         /* depth: nearer or equal only; written; a little nearer than it is */
    uint8_t textured, env, nota;        /* nota: the texel's alpha isn't used */
    uint8_t fog, filter, wu, wv;        /* filter 1 linear; wrap 0 repeat, 1 mirror, 2 clamp */
    uint8_t ref, wu2, wv2, pad;         /* below this alpha: not drawn */
    int32_t tex, tex2;                  /* textures' numbers */
    float su2, sv2;                     /* the second one's coordinates, of the first's */
    uint32_t fogCol, k;                 /* r g b */
    int16_t sc[4];                      /* the part of the screen that is drawn to: x, y (from the top), w, h */
    uint32_t colAnd, ofsOr;             /* of every vertex drawn with it in this picture (not compared) */
} GpuMat;
#define GPU_MAT_KEY offsetof(GpuMat, colAnd)

typedef struct GpuRun { uint32_t first, count; uint16_t mat; uint8_t place, phase; float z; } GpuRun;
typedef struct GpuUpload { int32_t tex; uint16_t w, h; uint32_t format, type; void *data; } GpuUpload;        /* no data: away with it */

#define GPU_MAX_VERTS 40000
#define GPU_MAX_IDX   (3 * 40000)
#define GPU_MAX_RUNS  8192
#define GPU_MAX_MATS  4096
#define GPU_MAX_TEX   4096

typedef struct GpuFrame {
    GpuVtx *v;
    uint16_t *idx;
    GpuRun *run;
    GpuMat *mat;
    GpuUpload *up;
    uint32_t nv, ni, nrun, nmat, nup, upMax;
    float bg[3];
} GpuFrame;

/* ---- the drawing side (gpu_draw_arm.c) */
int gpu_draw_start(void);               /* the window is there and the picture's size set */
GpuFrame *gpu_frame_get(void);          /* the next one to fill in, empty; waits for it */
void gpu_frame_put(GpuFrame *f);        /* filled in: drawn and shown when its turn comes */
void gpu_frame_wait(void);              /* until there is room for another */
void gpu_screen(int *w, int *h);
void gpu_perf(double *draw, double *swap, double *wait, unsigned *pics);
#endif
