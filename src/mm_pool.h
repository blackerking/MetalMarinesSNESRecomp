/* A few worker threads for the widescreen canvas: one job at a time, split
 * into pieces that the caller and the workers take as they come free. See
 * mm_pool.c. */
#ifndef MM_POOL_H
#define MM_POOL_H

/* One piece of a job: fn(ctx, begin, end) over [begin, end). */
typedef void (*MmPoolFn)(void *ctx, int begin, int end);

/* Runs fn over [0, n) in pieces of about `grain` items (at most 64 of them),
 * on the calling thread and the workers, and returns when every piece has
 * run. Each thread owns the same pieces from job to job and runs those first.
 * The pieces must not depend on each other. With no workers it is
 * fn(ctx, 0, n) on the caller. */
void MmPoolRun(MmPoolFn fn, void *ctx, int n, int grain);

/* How many threads take pieces, the caller included; 1 means no workers.
 * MM_AR_THREADS=<n> sets it, the default is decided once on first use. */
int MmPoolThreads(void);

#endif
