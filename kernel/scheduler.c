#include <stdint.h>
#include <stddef.h>
#include "kernel/scheduler.h"
#include "kernel/syscall.h"
#include "hal/pmm.h"
#include "hal/pit.h"

#define SCHED_MAX_THREADS 8u
#define NICE_MIN (-20)
#define NICE_MAX 19
#define KERNEL_CS 0x08u
#define KERNEL_DS 0x10u
#define CFS_TICK_UNIT 10000000u

/* Linux/CFS nice weights, indexed by nice + 20. */
static const uint32_t nice_weights[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
     9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
     1024,   820,   655,   526,   423,   335,   272,   215,   172,   137,
      110,    87,    70,    56,    45,    36,    29,    23,    18,    15
};

enum thread_state { THREAD_FREE, THREAD_RUNNABLE, THREAD_RUNNING, THREAD_ZOMBIE };

typedef struct sched_thread {
    uint32_t *saved_sp;
    void *stack_page;
    sched_thread_fn fn;
    void *arg;
    uint64_t vruntime;
    uint32_t weight;
    uint32_t id;
    enum thread_state state;
} sched_thread_t;

static sched_thread_t threads[SCHED_MAX_THREADS];
static sched_thread_t *runqueue[SCHED_MAX_THREADS];
static uint32_t runqueue_size;
static sched_thread_t idle_thread;
static sched_thread_t *current;
static sched_thread_t *pending_reap;
static uint32_t live_threads;
static volatile uint32_t timer_ticks;
static uint32_t next_id;
static uint64_t min_vruntime;
static int initialized;
static int started;

extern void idt_set_gate(uint8_t vec, uint32_t handler, uint8_t type_attr);
extern void scheduler_irq_entry(void);
extern void scheduler_resched_entry(void);
extern void scheduler_task_bootstrap(void);

static int thread_less(const sched_thread_t *a, const sched_thread_t *b)
{
    return a->vruntime < b->vruntime ||
           (a->vruntime == b->vruntime && a->id < b->id);
}

static void rq_insert(sched_thread_t *thread)
{
    if (runqueue_size >= SCHED_MAX_THREADS)
        return;
    uint32_t i = runqueue_size++;
    runqueue[i] = thread;
    while (i != 0) {
        uint32_t parent = (i - 1) / 2;
        if (!thread_less(runqueue[i], runqueue[parent]))
            break;
        sched_thread_t *tmp = runqueue[i];
        runqueue[i] = runqueue[parent];
        runqueue[parent] = tmp;
        i = parent;
    }
    thread->state = THREAD_RUNNABLE;
}

static sched_thread_t *rq_pop_min(void)
{
    if (runqueue_size == 0)
        return NULL;
    sched_thread_t *min = runqueue[0];
    runqueue_size--;
    if (runqueue_size == 0)
        return min;
    runqueue[0] = runqueue[runqueue_size];
    uint32_t i = 0;
    for (;;) {
        uint32_t left = i * 2 + 1;
        uint32_t right = left + 1;
        uint32_t best = i;
        if (left < runqueue_size && thread_less(runqueue[left], runqueue[best]))
            best = left;
        if (right < runqueue_size && thread_less(runqueue[right], runqueue[best]))
            best = right;
        if (best == i)
            break;
        sched_thread_t *tmp = runqueue[i];
        runqueue[i] = runqueue[best];
        runqueue[best] = tmp;
        i = best;
    }
    return min;
}

static void reap_pending(void)
{
    sched_thread_t *dead = pending_reap;
    if (dead == NULL || dead == current)
        return;
    pending_reap = NULL;
    if (dead->stack_page != NULL)
        pmm_free(dead->stack_page);
    dead->stack_page = NULL;
    dead->saved_sp = NULL;
    dead->fn = NULL;
    dead->arg = NULL;
    dead->state = THREAD_FREE;
}

static void update_min_vruntime(void)
{
    uint64_t candidate = UINT64_MAX;
    if (current != &idle_thread)
        candidate = current->vruntime;
    if (runqueue_size != 0 && runqueue[0]->vruntime < candidate)
        candidate = runqueue[0]->vruntime;
    if (candidate != UINT64_MAX && candidate > min_vruntime)
        min_vruntime = candidate;
}

static uint32_t *schedule_from_interrupt(uint32_t *saved_sp, int timer_tick)
{
    if (!initialized)
        return saved_sp;

    /* A pending zombie is now being reaped from a different thread's stack. */
    reap_pending();

    sched_thread_t *old = current;
    old->saved_sp = saved_sp;
    if (timer_tick)
        timer_ticks++;

    if (old != &idle_thread && old->state == THREAD_RUNNING) {
        if (timer_tick) {
            /* One timer quantum in virtual-time units, normalized to nice 0. */
            uint32_t quotient = CFS_TICK_UNIT / old->weight;
            uint32_t remainder = CFS_TICK_UNIT % old->weight;
            uint32_t delta = quotient * 1024u +
                             (remainder * 1024u) / old->weight;
            if (delta == 0)
                delta = 1;
            old->vruntime += delta;
        }
        rq_insert(old);
    } else if (old != &idle_thread && old->state == THREAD_ZOMBIE) {
        pending_reap = old;
    }

    sched_thread_t *next = rq_pop_min();
    if (next == NULL)
        next = &idle_thread;
    next->state = THREAD_RUNNING;
    current = next;
    update_min_vruntime();
    return next->saved_sp;
}

int sched_init(void)
{
    /* BSS is not assumed to be cleared by the boot path. */
    initialized = 0;
    started = 0;
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++) {
        threads[i].saved_sp = NULL;
        threads[i].stack_page = NULL;
        threads[i].fn = NULL;
        threads[i].arg = NULL;
        threads[i].vruntime = 0;
        threads[i].weight = 1024;
        threads[i].id = i + 1;
        threads[i].state = THREAD_FREE;
        runqueue[i] = NULL;
    }
    runqueue_size = 0;
    idle_thread.saved_sp = NULL;
    idle_thread.stack_page = NULL;
    idle_thread.fn = NULL;
    idle_thread.arg = NULL;
    idle_thread.vruntime = 0;
    idle_thread.weight = 1024;
    idle_thread.id = 0;
    idle_thread.state = THREAD_RUNNING;
    current = &idle_thread;
    pending_reap = NULL;
    live_threads = 0;
    timer_ticks = 0;
    next_id = 1;
    min_vruntime = 0;

    idt_set_gate(32, (uint32_t)(uintptr_t)scheduler_irq_entry, 0x8E);
    idt_set_gate(0x81, (uint32_t)(uintptr_t)scheduler_resched_entry, 0x8E);
    initialized = 1;
    return 0;
}

int sched_create(sched_thread_fn fn, void *arg, int nice)
{
    if (!initialized || started || fn == NULL || nice < NICE_MIN || nice > NICE_MAX)
        return -1;

    sched_thread_t *thread = NULL;
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++) {
        if (threads[i].state == THREAD_FREE) {
            thread = &threads[i];
            break;
        }
    }
    if (thread == NULL)
        return -1;

    void *stack = pmm_alloc();
    if (stack == NULL)
        return -1;

    /* Exact frame consumed by scheduler_irq_entry: gs..eax, then iret frame. */
    uint32_t *frame = (uint32_t *)((uintptr_t)stack + PAGE_SIZE) - 15;
    for (uint32_t i = 0; i < 15; i++)
        frame[i] = 0;
    frame[0] = KERNEL_DS;                          /* gs */
    frame[1] = KERNEL_DS;                          /* fs */
    frame[2] = KERNEL_DS;                          /* es */
    frame[3] = KERNEL_DS;                          /* ds */
    frame[8] = (uint32_t)(uintptr_t)thread;        /* ebx -> bootstrap arg */
    frame[12] = (uint32_t)(uintptr_t)scheduler_task_bootstrap;
    frame[13] = KERNEL_CS;
    frame[14] = 0x202;                             /* reserved bit + IF */

    thread->saved_sp = frame;
    thread->stack_page = stack;
    thread->fn = fn;
    thread->arg = arg;
    thread->vruntime = min_vruntime;
    thread->weight = nice_weights[nice - NICE_MIN];
    thread->id = next_id++;
    thread->state = THREAD_RUNNABLE;
    live_threads++;
    rq_insert(thread);
    return (int)thread->id;
}

int sched_start(void)
{
    if (!initialized || started)
        return -1;
    started = 1;
    if (!pit_start_100hz()) {
        /* No timer means no preemption: discard dormant tasks cleanly. */
        for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++) {
            if (threads[i].stack_page != NULL)
                pmm_free(threads[i].stack_page);
            threads[i].stack_page = NULL;
            threads[i].saved_sp = NULL;
            threads[i].state = THREAD_FREE;
        }
        runqueue_size = 0;
        live_threads = 0;
        return -1;
    }
    __asm__ volatile ("sti" ::: "memory");
    return 0;
}

uint32_t sched_ticks(void)
{
    return timer_ticks;
}

uint32_t sched_active_threads(void)
{
    uint32_t flags, count;
    __asm__ volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    count = live_threads;
    if (flags & 0x200)
        __asm__ volatile ("sti" ::: "memory");
    return count;
}

void sched_reap(void)
{
    uint32_t flags;
    __asm__ volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    reap_pending();
    if (flags & 0x200)
        __asm__ volatile ("sti" ::: "memory");
}

uint32_t *sched_timer_dispatch(uint32_t *saved_sp)
{
    return schedule_from_interrupt(saved_sp, 1);
}

uint32_t *sched_resched_dispatch(uint32_t *saved_sp)
{
    return schedule_from_interrupt(saved_sp, 0);
}

void sched_run_thread(void *opaque)
{
    sched_thread_t *thread = (sched_thread_t *)opaque;
    thread->fn(thread->arg);

    __asm__ volatile ("cli" ::: "memory");
    thread->state = THREAD_ZOMBIE;
    if (live_threads != 0)
        live_threads--;
    __asm__ volatile ("int $0x81" ::: "memory");
    for (;;)
        __asm__ volatile ("cli; hlt");
}
