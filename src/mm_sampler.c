/* MM_AOT_SAMPLE=1: a sampling profiler for the headless host.
 *
 * A second thread stops the main thread every ~250 microseconds, notes where
 * it was, and lets it go on. At exit the addresses are resolved through the
 * PDB to functions and source lines and the heaviest of both are printed.
 *
 * Written for the widescreen canvas, whose cost is spread across a few dozen
 * small helpers that /Ob2 inlines into each other: switching parts off one at
 * a time to see what they cost -- the method the RENDERER.md tables used --
 * does not say *which line* inside the per-pixel path the time is on, and
 * source lines survive inlining where function names do not.
 *
 * Windows only; elsewhere the two calls do nothing. */
#include "mm_sampler.h"

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma comment(lib, "dbghelp.lib")

static HANDLE s_target;
static HANDLE s_thread;
static volatile LONG s_run;
static DWORD64 *s_pc;
static size_t s_n, s_cap;

static DWORD WINAPI sampler_main(LPVOID unused) {
  (void)unused;
  LARGE_INTEGER f, t, next;
  QueryPerformanceFrequency(&f);
  const LONGLONG step = f.QuadPart / 4000;          /* every 250 us */
  QueryPerformanceCounter(&next);
  while (s_run) {
    next.QuadPart += step;
    do { YieldProcessor(); QueryPerformanceCounter(&t); } while (t.QuadPart < next.QuadPart);
    if (SuspendThread(s_target) == (DWORD)-1) continue;
    CONTEXT c;
    memset(&c, 0, sizeof c);
    c.ContextFlags = CONTEXT_CONTROL;
    if (GetThreadContext(s_target, &c) && s_n < s_cap) s_pc[s_n++] = c.Rip;
    ResumeThread(s_target);
  }
  return 0;
}

void MmSamplerStart(void) {
  if (!getenv("MM_AOT_SAMPLE") || s_thread) return;
  s_cap = 1u << 22;
  s_pc = (DWORD64 *)malloc(s_cap * sizeof *s_pc);
  if (!s_pc) return;
  DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                  &s_target, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, 0);
  s_run = 1;
  s_thread = CreateThread(NULL, 0, sampler_main, NULL, 0, NULL);
}

typedef struct { char key[256]; size_t n; } Bucket;

static int cmp_pc(const void *a, const void *b) {
  const DWORD64 x = *(const DWORD64 *)a, y = *(const DWORD64 *)b;
  return x < y ? -1 : x > y;
}
static int cmp_bucket(const void *a, const void *b) {
  const size_t x = ((const Bucket *)a)->n, y = ((const Bucket *)b)->n;
  return x < y ? 1 : x > y ? -1 : 0;
}

/* Add n samples under key, in a small open table that grows as it fills. */
static Bucket *s_tab;
static size_t s_tab_cap, s_tab_used;
static void bucket_add(const char *key, size_t n) {
  if (s_tab_used * 2 >= s_tab_cap) {
    const size_t cap = s_tab_cap ? s_tab_cap * 2 : 4096;
    Bucket *t = (Bucket *)calloc(cap, sizeof *t);
    if (!t) return;
    for (size_t i = 0; i < s_tab_cap; i++) {
      if (!s_tab[i].n) continue;
      size_t h = 5381;
      for (const char *k = s_tab[i].key; *k; k++) h = h * 33 + (unsigned char)*k;
      size_t j = h & (cap - 1);
      while (t[j].n) j = (j + 1) & (cap - 1);
      t[j] = s_tab[i];
    }
    free(s_tab);
    s_tab = t;
    s_tab_cap = cap;
  }
  size_t h = 5381;
  for (const char *k = key; *k; k++) h = h * 33 + (unsigned char)*k;
  size_t j = h & (s_tab_cap - 1);
  while (s_tab[j].n && strcmp(s_tab[j].key, key)) j = (j + 1) & (s_tab_cap - 1);
  if (!s_tab[j].n) { strncpy(s_tab[j].key, key, sizeof s_tab[j].key - 1); s_tab_used++; }
  s_tab[j].n += n;
}

static void print_table(const char *title, size_t total, int top) {
  Bucket *list = (Bucket *)malloc(s_tab_used * sizeof *list);
  size_t k = 0;
  for (size_t i = 0; i < s_tab_cap && list; i++) if (s_tab[i].n) list[k++] = s_tab[i];
  if (list) {
    qsort(list, k, sizeof *list, cmp_bucket);
    fprintf(stderr, "[sample] %s:\n", title);
    for (size_t i = 0; i < k && (int)i < top; i++)
      fprintf(stderr, "[sample] %6.2f%%  %s\n", 100.0 * list[i].n / total, list[i].key);
  }
  free(list);
  free(s_tab);
  s_tab = NULL;
  s_tab_cap = s_tab_used = 0;
}

void MmSamplerReport(void) {
  if (!s_thread) return;
  s_run = 0;
  WaitForSingleObject(s_thread, INFINITE);
  CloseHandle(s_thread);
  s_thread = NULL;
  if (!s_n) return;
  HANDLE proc = GetCurrentProcess();
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
  SymInitialize(proc, NULL, TRUE);
  qsort(s_pc, s_n, sizeof *s_pc, cmp_pc);
  const int top = getenv("MM_AOT_SAMPLE_TOP") ? atoi(getenv("MM_AOT_SAMPLE_TOP")) : 40;
  for (int pass = 0; pass < 2; pass++) {
    for (size_t i = 0; i < s_n;) {
      size_t j = i;
      while (j < s_n && s_pc[j] == s_pc[i]) j++;
      char key[256];
      if (pass == 0) {
        union { SYMBOL_INFO s; char buf[sizeof(SYMBOL_INFO) + 256]; } u;
        memset(&u, 0, sizeof u);
        u.s.SizeOfStruct = sizeof(SYMBOL_INFO);
        u.s.MaxNameLen = 255;
        DWORD64 disp = 0;
        if (SymFromAddr(proc, s_pc[i], &disp, &u.s)) snprintf(key, sizeof key, "%s", u.s.Name);
        else snprintf(key, sizeof key, "?? %llx", (unsigned long long)s_pc[i]);
      } else {
        IMAGEHLP_LINE64 line;
        memset(&line, 0, sizeof line);
        line.SizeOfStruct = sizeof line;
        DWORD d = 0;
        if (SymGetLineFromAddr64(proc, s_pc[i], &d, &line)) {
          const char *f = strrchr(line.FileName, '\\');
          snprintf(key, sizeof key, "%s:%lu", f ? f + 1 : line.FileName, line.LineNumber);
        } else {
          snprintf(key, sizeof key, "(no line)");
        }
      }
      bucket_add(key, j - i);
      i = j;
    }
    print_table(pass == 0 ? "functions" : "source lines", s_n, top);
  }
  fprintf(stderr, "[sample] %zu samples\n", s_n);
  SymCleanup(proc);
}

#else
void MmSamplerStart(void) {}
void MmSamplerReport(void) {}
#endif
