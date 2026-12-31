/* What setup_switch.c takes from libnx, for test-setup.sh */
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
typedef uint64_t u64;
typedef int Result;
typedef struct { pthread_t t; void (*f)(void *); void *arg; size_t stack; } Thread;
#define BIT(n) (1ull << (n))
#define R_FAILED(r) ((r) != 0)
enum { HidNpadButton_A = BIT(0), HidNpadButton_Plus = BIT(10), ApmCpuBoostMode_Normal = 0, ApmCpuBoostMode_FastLoad = 1 };
static inline void *thread_run(void *p) { Thread *t = p; t->f(t->arg); return NULL; }
static inline Result threadCreate(Thread *t, void (*f)(void *), void *arg, void *mem, size_t stack, int prio, int core)
{ (void)mem, (void)prio, (void)core; t->f = f; t->arg = arg; t->stack = stack; return 0; }
static inline Result threadStart(Thread *t)
{ pthread_attr_t a; pthread_attr_init(&a); return pthread_attr_setstacksize(&a, t->stack) || pthread_create(&t->t, &a, thread_run, t); }
static inline void threadWaitForExit(Thread *t) { pthread_join(t->t, NULL); }
static inline void threadClose(Thread *t) { (void)t; }
static inline void appletSetCpuBoostMode(int m) { (void)m; }
static inline void svcSleepThread(int64_t ns) { struct timespec s = { 0, ns }; nanosleep(&s, NULL); }
static inline u64 armGetSystemTick(void) { struct timespec s; clock_gettime(CLOCK_MONOTONIC, &s); return (u64)s.tv_sec * 1000000000u + (u64)s.tv_nsec; }
static inline u64 armTicksToNs(u64 t) { return t; }
