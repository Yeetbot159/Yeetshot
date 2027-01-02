/* (longshot) The preparation asked for by the launcher, with no game running (xbox/app/launcher.cpp's Precompile row):
   longshot_d3d12.dll's export longshot_d3d12_prepare (d3d_prepare_api.cpp, docs/d3d12.md section 3.9). Plain C: the launcher
   and the renderer are built by two compilers. */
#ifndef LONGSHOT_D3D12_PREPARE_API_H
#define LONGSHOT_D3D12_PREPARE_API_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LONGSHOT_PREPARE_VERSION = 2 };

/* The three steps: every shader of the game's list translated and kept on the disk; then the driver's pipelines made from those the
   game waits longest for: every one, kept on the disk, where the driver takes that; else as many as fit, held until the process ends; then, where the disk keeps them, those of the game's draws, as play and the players'
   lists name them */
enum { LONGSHOT_PREPARE_SHADERS = 0, LONGSHOT_PREPARE_PIPELINES = 1, LONGSHOT_PREPARE_DRAWS = 2, LONGSHOT_PREPARE_UNSEEN = 3 };

typedef struct LongshotPrepareAt {
    int step;
    uint32_t done, total;             /* programs looked at, or pipelines made */
    uint64_t work_done, work_total;   /* the same by the size of their code, which the time follows closer */
} LongshotPrepareAt;

typedef struct LongshotPrepareAsk {
    uint32_t version;   /* LONGSHOT_PREPARE_VERSION */
    int workers;        /* threads to make shaders on, as no game needs them; 0: as in the game */
    const char *list;   /* longshot_shaders.bin, in UTF-8 */
    void *ctx;
    void (*log)(const char *line);                        /* any thread, until the process ends */
    int (*at)(void *ctx, const LongshotPrepareAt *at);    /* the caller's thread, some times a second; not 0: stop here */
} LongshotPrepareAsk;

enum {
    LONGSHOT_PREPARE_DONE = 0,
    LONGSHOT_PREPARE_STOPPED = 1,       /* `at` said so: what was made is kept */
    LONGSHOT_PREPARE_NO_LIST = 2,       /* there is no list there, or it does not read */
    LONGSHOT_PREPARE_NO_RENDERER = 3,   /* no device or no translator, or nowhere to keep the shaders: the log says which */
    LONGSHOT_PREPARE_LOST = 4           /* the driver stopped: this process can start no game */
};

typedef struct LongshotPrepareGot {
    int result;
    uint32_t shaders, shaders_kept, shaders_left;   /* translated now, kept from before, left to the game */
    uint32_t pipelines, pipelines_kept;             /* made now, on the disk from before */
    uint32_t pipelines_saved;                       /* 1: they stay on the disk; 0: held until the process ends */
    uint32_t memory_short;                          /* 1: more pipelines would have taken the memory the game needs */
    uint32_t memory_mb;                             /* what the process has in use now */
} LongshotPrepareGot;

typedef void (*longshot_d3d12_prepare_fn)(const LongshotPrepareAsk *ask, LongshotPrepareGot *got);

#ifdef __cplusplus
}
#endif
#endif
