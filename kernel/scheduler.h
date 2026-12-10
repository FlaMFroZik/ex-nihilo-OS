#ifndef SCHEDULER_H
#define SCHEDULER_H

#include <stdint.h>

typedef void (*sched_thread_fn)(void *arg);

/* Start the single-CPU CFS scheduler after paging and syscall_cpu_init. */
int sched_init(void);
int sched_create(sched_thread_fn fn, void *arg, int nice);
int sched_create_user(uint32_t entry, void *arg, int detached);
int sched_create_user_process(uint32_t *directory, uint32_t entry,
                              uint32_t user_sp, uint32_t pid, void *owner,
                              void (*owner_release)(void *));
int sched_start(void);
void sched_adopt_user_main(void);
uint32_t sched_ticks(void);
int sched_timer_enabled(void);
uint32_t sched_active_threads(void);
void sched_idle_wait(void);
uint32_t sched_current_id(void);
uint32_t sched_current_pid(void);
int sched_join(uint32_t id, void **retval);
int sched_detach(uint32_t id);
int sched_exec_allowed(void);
void sched_reap(void);
void sched_yield_current(void);
int sched_exit_current(void *retval);
int sched_handle_user_fault(void);
int sched_handle_sys_exit(uint32_t code);

/* Assembly interrupt stubs call these with a saved register frame. */
uint32_t *sched_timer_dispatch(uint32_t *saved_sp);
uint32_t *sched_resched_dispatch(uint32_t *saved_sp);
void sched_run_thread(void *thread);
void sched_user_thread_bootstrap(void *start_routine, void *arg);

#endif
