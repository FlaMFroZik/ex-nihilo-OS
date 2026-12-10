#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stdint.h>

typedef void (*sched_thread_fn)(void *arg);

/* Start the single-CPU, preemptive CFS-style kernel-thread scheduler.
 * Call after syscall_cpu_init(), paging_init(), and pmm_init(). */
int sched_init(void);
int sched_create(sched_thread_fn fn, void *arg, int nice);
int sched_start(void);
uint32_t sched_ticks(void);
uint32_t sched_active_threads(void);
void sched_reap(void);

/* Assembly interrupt stubs call this with a saved register frame. */
uint32_t *sched_timer_dispatch(uint32_t *saved_sp);
uint32_t *sched_resched_dispatch(uint32_t *saved_sp);
void sched_run_thread(void *thread);

#endif
