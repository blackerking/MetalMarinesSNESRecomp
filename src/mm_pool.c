/* The canvas's worker threads.
 *
 * A canvas row is handed over by the PPU one line at a time, and the emulated
 * CPU runs for the next line in between -- about 7 microseconds of it. So a
 * job is small (one row: 15 to 35 us of work at 684 to 1366 pixels) and they
 * come close together, which decides the shape of this:
 *
 * - The caller takes pieces too, and waits only for pieces somebody has
 *   taken. A worker that is still asleep when a job comes in simply misses
 *   it; nothing waits for it to wake.
 * - Between jobs a worker spins for a while before it sleeps. Waking a
 *   sleeping thread costs tens of microseconds, longer than a row, so the
 *   workers stay awake through a frame's rows and go to sleep in the gap
 *   between frames, where the loop waits for the audio and the screen.
 *   Sleeping at once instead made the landing 12.3 ms a frame against 8.7
 *   on one thread: a wake-up for every row.
 * - Every thread owns the same stretch of every job -- the same columns of
 *   every row -- and takes its own pieces first, then whatever the others
 *   have not got to, from the far end. A row's columns read the same tiles
 *   as the row above's, so a thread that keeps its columns finds them in its
 *   own cache.
 * - Each piece is marked ready for this job's generation when the job is
 *   published and is taken by swapping that mark for "taken". A worker that
 *   is a job behind can only ever match a mark that is gone, so it cannot
 *   take a piece of a job it has not seen; and the job's parameters change
 *   only once every piece of the previous one is done, so whoever holds a
 *   piece reads them safely.
 *
 * Windows only; elsewhere every job runs on the caller. */
#include "mm_pool.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32
#include <windows.h>
#pragma comment(lib, "synchronization.lib")

/* Four threads and 50 us of spinning, measured on this machine in two moods.
 * Quiet, more threads keep paying: six is best, four within a few percent.
 * Under load from elsewhere the emulation between the rows -- which runs on
 * the caller alone -- suffers from every worker spinning beside it, and at
 * 684 pixels two or three were best and four a little behind, at 1366 three
 * and four even. Four gives up little in the second and most of the first.
 * MM_AR_THREADS and MM_AR_SPIN_US override. */
enum { kMaxThreads = 16, kDefaultThreads = 4, kSpinMicros = 50, kMaxPieces = 64 };

static struct { MmPoolFn fn; void *ctx; int n, pieces; } s_job;
/* Each on a cache line of its own: they are what the threads write. */
static __declspec(align(64)) volatile LONG64 s_ticket;  /* the job's generation */
static __declspec(align(64)) volatile LONG s_done;      /* items of this job finished */
static struct { __declspec(align(64)) volatile LONG64 mark; } s_piece[kMaxPieces];
static volatile LONG s_sleepers;
static LONG64 s_gen;
static LONG64 s_spin_ticks;
static int s_threads;                 /* 0 until decided */

static LONG64 ready(LONG64 gen) { return gen * 2; }
static LONG64 taken(LONG64 gen) { return gen * 2 + 1; }

/* MM_AR_POOLSTAT=1: at exit, how many jobs there were, who ran their pieces
 * and how long a piece took on each side, how many were taken from another
 * thread's stretch, and how long the caller waited for the workers' last
 * ones. A piece taking longer in company than alone is threads getting in
 * each other's way; the caller and the workers differing is the cores they
 * run on. */
static int s_stat = -1;
static LONG64 s_stat_jobs;
static volatile LONG64 s_stat_pieces[2], s_stat_ticks[2];   /* [0] caller, [1] workers */
static volatile LONG64 s_stat_stolen;
static LONG64 s_stat_wait;

static void stat_report(void) {
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  const double us = 1e6 / (double)f.QuadPart;
  fprintf(stderr, "[pool] %d threads, %lld jobs, pieces: caller %lld, workers %lld, "
          "%lld not their own; caller waited %.3f ms in all\n", s_threads, s_stat_jobs,
          s_stat_pieces[0], s_stat_pieces[1], s_stat_stolen,
          (double)s_stat_wait * us / 1000.0);
  for (int k = 0; k < 2; k++)
    if (s_stat_pieces[k])
      fprintf(stderr, "[pool] %s: %.2f us a piece\n", k ? "workers" : "caller",
              (double)s_stat_ticks[k] * us / (double)s_stat_pieces[k]);
}

/* Piece i of job `gen`, if it is still there to take. */
static void try_piece(int i, LONG64 gen, int self, bool own) {
  if (s_piece[i].mark != ready(gen)) return;
  if (InterlockedCompareExchange64(&s_piece[i].mark, taken(gen), ready(gen)) != ready(gen))
    return;
  const int n = s_job.n, pieces = s_job.pieces;
  const int b = (int)((long long)n * i / pieces), e = (int)((long long)n * (i + 1) / pieces);
  if (s_stat > 0) {
    const int k = self ? 1 : 0;
    LARGE_INTEGER q0, q1;
    QueryPerformanceCounter(&q0);
    s_job.fn(s_job.ctx, b, e);
    QueryPerformanceCounter(&q1);
    InterlockedAdd64(&s_stat_ticks[k], q1.QuadPart - q0.QuadPart);
    InterlockedIncrement64(&s_stat_pieces[k]);
    if (!own) InterlockedIncrement64(&s_stat_stolen);
  } else {
    s_job.fn(s_job.ctx, b, e);
  }
  InterlockedAdd(&s_done, e - b);
}

/* Thread `self`'s share of job `gen`: its own stretch first, front to back,
 * then the others', each from its far end. */
static void run_job(int self, LONG64 gen) {
  const int pieces = s_job.pieces;     /* may be a newer job's; try_piece checks */
  if (pieces < 1 || pieces > kMaxPieces) return;
  const int per = (pieces + s_threads - 1) / s_threads;
  const int own0 = self * per, own1 = own0 + per < pieces ? own0 + per : pieces;
  for (int i = own0; i < own1; i++) try_piece(i, gen, self, true);
  for (int k = 1; k < s_threads; k++) {
    const int other = (self + k) % s_threads;
    const int a = other * per, z = a + per < pieces ? a + per : pieces;
    for (int i = z - 1; i >= a; i--) try_piece(i, gen, self, false);
  }
}

static DWORD WINAPI worker_main(LPVOID arg) {
  const int self = (int)(intptr_t)arg;
  for (;;) {
    LONG64 seen = s_ticket;
    if (seen) run_job(self, seen);
    LARGE_INTEGER start, now;
    QueryPerformanceCounter(&start);
    for (unsigned k = 1; s_ticket == seen; k++) {
      YieldProcessor();
      if (k % 64) continue;
      QueryPerformanceCounter(&now);
      if (now.QuadPart - start.QuadPart < s_spin_ticks) continue;
      InterlockedIncrement(&s_sleepers);
      while (s_ticket == seen)
        WaitOnAddress((volatile VOID *)&s_ticket, &seen, sizeof seen, INFINITE);
      InterlockedDecrement(&s_sleepers);
    }
  }
}

int MmPoolThreads(void) {
  if (s_threads) return s_threads;
  int want = kDefaultThreads;
  const char *e = getenv("MM_AR_THREADS");
  if (e && *e) {
    want = atoi(e);
  } else {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    if ((int)si.dwNumberOfProcessors < want) want = (int)si.dwNumberOfProcessors;
  }
  if (want < 1) want = 1;
  if (want > kMaxThreads) want = kMaxThreads;
  s_stat = getenv("MM_AR_POOLSTAT") != NULL;
  if (s_stat) atexit(stat_report);
  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  const char *spin = getenv("MM_AR_SPIN_US");
  s_spin_ticks = f.QuadPart * (spin && *spin ? atoi(spin) : kSpinMicros) / 1000000;
  /* Set before the workers start: their stretches are sized by it. One that
   * fails to start leaves its stretch to the others, who take it like any
   * piece not their own. */
  s_threads = want;
  for (int i = 1; i < want; i++) {
    HANDLE h = CreateThread(NULL, 0, worker_main, (LPVOID)(intptr_t)i, 0, NULL);
    if (h) CloseHandle(h);
  }
  return s_threads;
}

void MmPoolRun(MmPoolFn fn, void *ctx, int n, int grain) {
  if (n <= 0) return;
  if (grain < 1) grain = 1;
  int pieces = n / grain;
  if (pieces > kMaxPieces) pieces = kMaxPieces;
  if (MmPoolThreads() <= 1 || pieces <= 1) {
    fn(ctx, 0, n);
    return;
  }
  s_job.fn = fn;
  s_job.ctx = ctx;
  s_job.n = n;
  s_job.pieces = pieces;
  s_done = 0;
  const LONG64 gen = ++s_gen;
  for (int i = 0; i < pieces; i++) s_piece[i].mark = ready(gen);
  InterlockedExchange64(&s_ticket, gen);
  if (s_sleepers) WakeByAddressAll((PVOID)&s_ticket);
  run_job(0, gen);
  if (s_stat > 0) {
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    while (s_done < n) YieldProcessor();
    QueryPerformanceCounter(&b);
    s_stat_jobs++;
    s_stat_wait += b.QuadPart - a.QuadPart;
    return;
  }
  while (s_done < n) YieldProcessor();
}

#else
int MmPoolThreads(void) { return 1; }
void MmPoolRun(MmPoolFn fn, void *ctx, int n, int grain) {
  (void)grain;
  if (n > 0) fn(ctx, 0, n);
}
#endif
