/* How busy the game keeps the processor (longshot/stats load: LsFrameStats cpu_load): its CPU time against every core's, over
   the last second or more. Pure: the clock and the CPU time come from the caller (host/rx_backend.c rx_frame_stats;
   tests/test_process_load.py). */
#ifndef HOST_PROCESS_LOAD_H
#define HOST_PROCESS_LOAD_H
#include <stdint.h>

#define PROCESS_LOAD_EVERY_NS 1000000000LL

typedef struct ProcessLoad {
    int64_t at, cpu;   /* the last reading: the clock and the process's CPU time so far, ns; at 0 none yet */
    float percent;     /* over the stretch before it; negative not known yet */
} ProcessLoad;

/* 1: a second has gone since the last reading, and process_load_take is due */
static inline int process_load_due(const ProcessLoad *l, int64_t now) {
    return !l->at || now < l->at || now - l->at >= PROCESS_LOAD_EVERY_NS;
}
/* a reading. One long after the last (the lines just turned on again) starts anew: not an average since then */
static inline void process_load_take(ProcessLoad *l, int64_t now, int64_t cpu, int cores) {
    const int64_t gone = now - l->at;
    l->percent = -1;
    if (l->at && gone > 0 && gone < 3 * PROCESS_LOAD_EVERY_NS && cores > 0 && cpu > 0 && cpu >= l->cpu) {
        const double p = 100.0 * (double)(cpu - l->cpu) / ((double)gone * cores);
        l->percent = p > 100 ? 100.0f : (float)p;
    }
    l->at = now, l->cpu = cpu;
}
#endif
