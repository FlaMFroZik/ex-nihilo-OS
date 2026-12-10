#include <stdint.h>
#include <stddef.h>
#include "kernel/scheduler.h"
#include "kernel/syscall.h"
#include "kernel/paging.h"
#include "hal/pmm.h"
#include "hal/pit.h"

#define SCHED_MAX_THREADS 8u
#define RUNQUEUE_CAPACITY (SCHED_MAX_THREADS + 1u)
#define NICE_MIN (-20)
#define NICE_MAX 19
#define KERNEL_CS 0x08u
#define KERNEL_DS 0x10u
#define USER_CS 0x1Bu
#define USER_DS 0x23u
#define BOOT_KERNEL_STACK_TOP 0x8F000u
#define CFS_TICK_UNIT 10000000u
#define ERR_EINVAL 22
#define ERR_EAGAIN 11
#define ERR_ENOMEM 12
#define ERR_ESRCH 3
#define ERR_EDEADLK 35
#define ERR_ENOSYS 38

/* Linux/CFS nice weights, indexed by nice + 20. */
static const uint32_t nice_weights[40] = {
    88761, 71755, 56483, 46273, 36291, 29154, 23254, 18705, 14949, 11916,
     9548,  7620,  6100,  4904,  3906,  3121,  2501,  1991,  1586,  1277,
     1024,   820,   655,   526,   423,   335,   272,   215,   172,   137,
      110,    87,    70,    56,    45,    36,    29,    23,    18,    15
};

enum thread_state {
    THREAD_FREE, THREAD_RUNNABLE, THREAD_RUNNING, THREAD_BLOCKED,
    THREAD_ZOMBIE, THREAD_IDLE
};

typedef struct sched_thread sched_thread_t;
struct sched_thread {
    uint32_t *saved_sp;
    void *kernel_stack;
    void *user_stack;
    sched_thread_fn fn;
    void *arg;
    void *exit_value;
    sched_thread_t *joiner;
    uint64_t vruntime;
    uint32_t weight;
    uint32_t id;
    uint32_t pid;
    uint32_t *page_directory;
    void *owner;
    void (*owner_release)(void *);
    enum thread_state state;
    uint8_t user_mode;
    uint8_t detached;
};

static sched_thread_t threads[SCHED_MAX_THREADS];
static sched_thread_t *runqueue[RUNQUEUE_CAPACITY];
static uint32_t runqueue_size;
static sched_thread_t main_thread;        /* bootstrap/kernel and process leader */
static sched_thread_t idle_thread;        /* dedicated hlt context */
static sched_thread_t *current;
static sched_thread_t *pending_reap;
static uint32_t live_threads;
static volatile uint32_t timer_ticks;
static uint32_t next_id;
static uint64_t min_vruntime;
static int initialized;
static int started;
static int timer_available;

extern void idt_set_gate(uint8_t vec, uint32_t handler, uint8_t type_attr);
extern void tss_set_esp0(uint32_t esp0);
extern uint32_t syscall_main_esp0(void);
extern void syscall_enable_user_preemption(void);
extern void scheduler_irq_entry(void);
extern void scheduler_resched_entry(void);
extern void scheduler_task_bootstrap(void);
extern void scheduler_idle_bootstrap(void);
extern void sched_user_thread_bootstrap(void *start_routine, void *arg);

static int thread_less(const sched_thread_t *a, const sched_thread_t *b)
{
    return a->vruntime < b->vruntime ||
           (a->vruntime == b->vruntime && a->id < b->id);
}

static void rq_insert(sched_thread_t *thread)
{
    if (runqueue_size >= RUNQUEUE_CAPACITY)
        return;
    uint32_t i = runqueue_size++;
    runqueue[i] = thread;
    thread->state = THREAD_RUNNABLE;
    while (i != 0) {
        uint32_t parent = (i - 1) / 2;
        if (!thread_less(runqueue[i], runqueue[parent]))
            break;
        sched_thread_t *tmp = runqueue[i];
        runqueue[i] = runqueue[parent];
        runqueue[parent] = tmp;
        i = parent;
    }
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

static void reset_thread(sched_thread_t *thread)
{
    thread->saved_sp = NULL;
    thread->kernel_stack = NULL;
    thread->user_stack = NULL;
    thread->fn = NULL;
    thread->arg = NULL;
    thread->exit_value = NULL;
    thread->joiner = NULL;
    thread->vruntime = 0;
    thread->weight = 1024;
    thread->id = 0;
    thread->pid = 0;
    thread->page_directory = NULL;
    thread->owner = NULL;
    thread->owner_release = NULL;
    thread->state = THREAD_FREE;
    thread->user_mode = 0;
    thread->detached = 0;
}

/* Called only after the scheduler has switched away from the dead stack. */
static void reap_pending(void)
{
    sched_thread_t *dead = pending_reap;
    if (dead == NULL || dead == current)
        return;
    pending_reap = NULL;
    if (dead->user_stack != NULL) {
        uint32_t addr = (uint32_t)(uintptr_t)dead->user_stack;
        paging_map_in(dead->page_directory, addr, addr, PAGE_SIZE, 0, 1);
        pmm_free(dead->user_stack);
        dead->user_stack = NULL;
    }
    if (dead->kernel_stack != NULL) {
        pmm_free(dead->kernel_stack);
        dead->kernel_stack = NULL;
    }
    dead->saved_sp = NULL;
    if (dead->owner_release != NULL) {
        void (*release)(void *) = dead->owner_release;
        void *owner = dead->owner;
        dead->owner_release = NULL;
        dead->owner = NULL;
        release(owner);
    }
    if (dead->detached)
        reset_thread(dead);
    else
        dead->state = THREAD_ZOMBIE;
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

static uint32_t kernel_stack_top(const sched_thread_t *thread)
{
    if (thread == &main_thread)
        return syscall_main_esp0();
    if (thread->kernel_stack != NULL)
        return (uint32_t)(uintptr_t)thread->kernel_stack + PAGE_SIZE;
    return BOOT_KERNEL_STACK_TOP;
}

static uint32_t *schedule_from_interrupt(uint32_t *saved_sp, int timer_tick)
{
    if (!initialized)
        return saved_sp;

    /* A previous zombie can now be reaped from this different stack. */
    reap_pending();
    sched_thread_t *old = current;
    old->saved_sp = saved_sp;
    if (timer_tick)
        timer_ticks++;

    if (old->state == THREAD_RUNNING) {
        if (old != &idle_thread) {
            uint32_t exec = timer_tick ? CFS_TICK_UNIT : CFS_TICK_UNIT / 10u;
            uint32_t quotient = exec / old->weight;
            uint32_t remainder = exec % old->weight;
            uint32_t delta = quotient * 1024u +
                             (remainder * 1024u) / old->weight;
            old->vruntime += delta ? delta : 1;
        }
        rq_insert(old);
    } else if (old->state == THREAD_ZOMBIE) {
        pending_reap = old;
    }

    sched_thread_t *next = rq_pop_min();
    if (next == NULL)
        next = (main_thread.state == THREAD_IDLE && main_thread.saved_sp != NULL)
                   ? &main_thread : &idle_thread;
    next->state = (next == &idle_thread) ? THREAD_IDLE : THREAD_RUNNING;
    current = next;
    if (next->page_directory == NULL)
        next->page_directory = main_thread.page_directory;
    paging_switch_directory(next->page_directory);
    tss_set_esp0(kernel_stack_top(next));
    update_min_vruntime();
    return next->saved_sp;
}

static void init_frame_kernel(sched_thread_t *thread, void *stack,
                              uint32_t entry, uint32_t ebx, uint32_t eflags)
{
    uint32_t *frame = (uint32_t *)((uintptr_t)stack + PAGE_SIZE) - 15;
    for (uint32_t i = 0; i < 15; i++)
        frame[i] = 0;
    frame[0] = KERNEL_DS;                 /* gs */
    frame[1] = KERNEL_DS;                 /* fs */
    frame[2] = KERNEL_DS;                 /* es */
    frame[3] = KERNEL_DS;                 /* ds */
    frame[8] = ebx;                       /* saved EBX */
    frame[12] = entry;
    frame[13] = KERNEL_CS;
    frame[14] = eflags;
    thread->saved_sp = frame;
}

static sched_thread_t *find_thread(uint32_t id)
{
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++)
        if (threads[i].state != THREAD_FREE && threads[i].id == id)
            return &threads[i];
    return NULL;
}

int sched_init(void)
{
    initialized = 0;
    started = 0;
    timer_available = 0;
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++) {
        reset_thread(&threads[i]);
        runqueue[i] = NULL;
    }
    runqueue[ SCHED_MAX_THREADS ] = NULL;
    runqueue_size = 0;

    reset_thread(&main_thread);
    main_thread.id = 1;
    main_thread.pid = 1;
    main_thread.page_directory = paging_current_directory();
    main_thread.weight = 1024;
    main_thread.state = THREAD_RUNNING;
    main_thread.vruntime = 0;

    reset_thread(&idle_thread);
    idle_thread.id = 0;
    idle_thread.pid = 0;
    idle_thread.page_directory = main_thread.page_directory;
    idle_thread.weight = 1024;
    idle_thread.state = THREAD_IDLE;
    idle_thread.kernel_stack = pmm_alloc();
    if (idle_thread.kernel_stack == NULL)
        return -ERR_ENOMEM;
    init_frame_kernel(&idle_thread, idle_thread.kernel_stack,
                      (uint32_t)(uintptr_t)scheduler_idle_bootstrap, 0, 0x002);

    current = &main_thread;
    pending_reap = NULL;
    live_threads = 0;
    timer_ticks = 0;
    next_id = 2;
    min_vruntime = 0;

    idt_set_gate(32, (uint32_t)(uintptr_t)scheduler_irq_entry, 0x8E);
    idt_set_gate(0x81, (uint32_t)(uintptr_t)scheduler_resched_entry, 0x8E);
    tss_set_esp0(BOOT_KERNEL_STACK_TOP);
    initialized = 1;
    return 0;
}

static sched_thread_t *alloc_thread(void)
{
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++)
        if (threads[i].state == THREAD_FREE)
            return &threads[i];
    return NULL;
}

int sched_create(sched_thread_fn fn, void *arg, int nice)
{
    if (!initialized || started || fn == NULL || nice < NICE_MIN || nice > NICE_MAX)
        return -ERR_EINVAL;
    sched_thread_t *thread = alloc_thread();
    if (thread == NULL)
        return -ERR_EAGAIN;
    void *stack = pmm_alloc();
    if (stack == NULL)
        return -ERR_ENOMEM;

    thread->kernel_stack = stack;
    thread->fn = fn;
    thread->arg = arg;
    thread->id = next_id++;
    thread->pid = 0;
    thread->page_directory = main_thread.page_directory;
    thread->weight = nice_weights[nice - NICE_MIN];
    thread->vruntime = min_vruntime;
    thread->detached = 1;              /* internal demo threads auto-reap */
    thread->state = THREAD_RUNNABLE;
    init_frame_kernel(thread, stack, (uint32_t)(uintptr_t)scheduler_task_bootstrap,
                      (uint32_t)(uintptr_t)thread, 0x202);
    live_threads++;
    rq_insert(thread);
    return (int)thread->id;
}

int sched_create_user(uint32_t entry, void *arg, int detached)
{
    if (!initialized || !started || !timer_available || entry == 0 ||
        !paging_user_range(entry, 1, 0))
        return -ERR_EINVAL;
    sched_thread_t *thread = alloc_thread();
    if (thread == NULL)
        return -ERR_EAGAIN;
    void *kstack = pmm_alloc();
    if (kstack == NULL)
        return -ERR_ENOMEM;
    void *ustack = pmm_alloc();
    if (ustack == NULL) {
        pmm_free(kstack);
        return -ERR_ENOMEM;
    }
    for (uint32_t i = 0; i < PAGE_SIZE; i++)
        ((uint8_t *)ustack)[i] = 0;
    paging_map((uint32_t)(uintptr_t)ustack, PAGE_SIZE, 1, 1);

    thread->kernel_stack = kstack;
    thread->user_stack = ustack;
    thread->id = next_id++;
    thread->pid = current->pid;
    thread->page_directory = current->page_directory;
    thread->owner = NULL;
    thread->owner_release = NULL;
    thread->weight = 1024;
    thread->vruntime = min_vruntime;
    thread->detached = (uint8_t)(detached != 0);
    thread->user_mode = 1;
    thread->state = THREAD_RUNNABLE;

    /* At C entry ESP%16==12: return address, start routine, and arg. */
    uint32_t user_sp = (uint32_t)(uintptr_t)ustack + PAGE_SIZE - 20;
    uint32_t *user_words = (uint32_t *)(uintptr_t)user_sp;
    user_words[0] = 0; /* bootstrap never returns */
    user_words[1] = entry;
    user_words[2] = (uint32_t)(uintptr_t)arg;

    uint32_t *frame = (uint32_t *)((uintptr_t)kstack + PAGE_SIZE) - 17;
    for (uint32_t i = 0; i < 17; i++)
        frame[i] = 0;
    frame[0] = USER_DS;
    frame[1] = USER_DS;
    frame[2] = USER_DS;
    frame[3] = USER_DS;
    frame[12] = (uint32_t)(uintptr_t)sched_user_thread_bootstrap;
    frame[13] = USER_CS;
    frame[14] = 0x202;
    frame[15] = user_sp;
    frame[16] = USER_DS;
    thread->saved_sp = frame;
    live_threads++;
    rq_insert(thread);
    return (int)thread->id;
}

int sched_create_user_process(uint32_t *directory, uint32_t entry,
                              uint32_t user_sp, uint32_t pid, void *owner,
                              void (*owner_release)(void *))
{
    if (!initialized || !started || !timer_available || directory == NULL ||
        entry == 0 || user_sp == 0 || pid < 2 || owner_release == NULL)
        return -ERR_EINVAL;
    sched_thread_t *thread = alloc_thread();
    if (thread == NULL)
        return -ERR_EAGAIN;
    void *kstack = pmm_alloc();
    if (kstack == NULL)
        return -ERR_ENOMEM;

    thread->kernel_stack = kstack;
    thread->user_stack = NULL; /* process owner manages its stack page */
    thread->fn = NULL;
    thread->arg = NULL;
    thread->exit_value = NULL;
    thread->joiner = NULL;
    thread->id = next_id++;
    thread->pid = pid;
    thread->page_directory = directory;
    thread->owner = owner;
    thread->owner_release = owner_release;
    thread->weight = 1024;
    thread->vruntime = min_vruntime;
    thread->state = THREAD_RUNNABLE;
    thread->user_mode = 1;
    thread->detached = 1;

    uint32_t *frame = (uint32_t *)((uintptr_t)kstack + PAGE_SIZE) - 17;
    for (uint32_t i = 0; i < 17; i++)
        frame[i] = 0;
    frame[0] = USER_DS;
    frame[1] = USER_DS;
    frame[2] = USER_DS;
    frame[3] = USER_DS;
    frame[12] = entry;
    frame[13] = USER_CS;
    frame[14] = 0x202;
    frame[15] = user_sp;
    frame[16] = USER_DS;
    thread->saved_sp = frame;
    live_threads++;
    rq_insert(thread);
    return (int)thread->id;
}

int sched_start(void)
{
    if (!initialized || started)
        return -ERR_EINVAL;
    started = 1;
    if (!pit_start_100hz()) {
        for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++) {
            if (threads[i].kernel_stack != NULL)
                pmm_free(threads[i].kernel_stack);
            reset_thread(&threads[i]);
        }
        runqueue_size = 0;
        live_threads = 0;
        pmm_free(idle_thread.kernel_stack);
        idle_thread.kernel_stack = NULL;
        idle_thread.saved_sp = NULL;
        return -ERR_ENOSYS;
    }
    timer_available = 1;
    syscall_enable_user_preemption();
    __asm__ volatile ("sti" ::: "memory");
    return 0;
}

void sched_adopt_user_main(void)
{
    if (!initialized || !started || !timer_available)
        return;
    main_thread.user_mode = 1;
    tss_set_esp0(BOOT_KERNEL_STACK_TOP);
}

uint32_t sched_ticks(void)
{
    return timer_ticks;
}

int sched_timer_enabled(void)
{
    return started && timer_available;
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

void sched_idle_wait(void)
{
    if (!started || !timer_available || current != &main_thread)
        return;
    __asm__ volatile ("cli" ::: "memory");
    if (live_threads == 0) {
        __asm__ volatile ("sti" ::: "memory");
        return;
    }
    main_thread.state = THREAD_IDLE;
    __asm__ volatile ("sti; hlt; cli" ::: "memory");
    if (current == &main_thread)
        main_thread.state = THREAD_RUNNING;
    __asm__ volatile ("sti" ::: "memory");
}

uint32_t sched_current_id(void)
{
    return current ? current->id : 0;
}

uint32_t sched_current_pid(void)
{
    return current ? current->pid : 1;
}

void sched_reap(void)
{
    uint32_t flags;
    __asm__ volatile ("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    reap_pending();
    if (flags & 0x200)
        __asm__ volatile ("sti" ::: "memory");
}

int sched_join(uint32_t id, void **retval)
{
    if (!started || !timer_available)
        return -ERR_ENOSYS;
    if (current == NULL || current == &idle_thread)
        return -ERR_EINVAL;
    sched_thread_t *target = find_thread(id);
    if (target == NULL)
        return -ERR_ESRCH;
    if (target == current)
        return -ERR_EDEADLK;
    if (target->detached || target->joiner != NULL)
        return -ERR_EINVAL;

    if (target->state != THREAD_ZOMBIE) {
        target->joiner = current;
        current->state = THREAD_BLOCKED;
        __asm__ volatile ("int $0x81" ::: "memory");
        if (target->state != THREAD_ZOMBIE)
            return -ERR_EINVAL;
    }
    reap_pending();
    if (retval != NULL)
        *retval = target->exit_value;
    reset_thread(target);
    return 0;
}

int sched_detach(uint32_t id)
{
    if (!started || !timer_available)
        return -ERR_ENOSYS;
    sched_thread_t *target = find_thread(id);
    if (target == NULL)
        return -ERR_ESRCH;
    if (target->detached || target->joiner != NULL)
        return -ERR_EINVAL;
    target->detached = 1;
    if (target->state == THREAD_ZOMBIE) {
        if (pending_reap == target)
            reap_pending();
        else
            reset_thread(target);
    }
    return 0;
}

int sched_exec_allowed(void)
{
    if (!initialized)
        return 1;                   /* initial built-in user demo */
    if (current != &main_thread)
        return 0;                   /* legacy exec loader owns only pid 1 */
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++)
        if (threads[i].state != THREAD_FREE && threads[i].user_mode &&
            threads[i].pid == current->pid)
            return 0;
    reap_pending();
    for (uint32_t i = 0; i < SCHED_MAX_THREADS; i++)
        if (threads[i].state == THREAD_ZOMBIE)
            reset_thread(&threads[i]);
    return 1;
}

void sched_yield_current(void)
{
    if (started && timer_available)
        __asm__ volatile ("int $0x81" ::: "memory");
}

int sched_exit_current(void *retval)
{
    if (!started || !timer_available)
        return -ERR_ENOSYS;
    if (current == &main_thread)
        return -ERR_ENOSYS;
    if (current == &idle_thread || current->state != THREAD_RUNNING)
        return -ERR_EINVAL;

    __asm__ volatile ("cli" ::: "memory");
    current->exit_value = retval;
    current->state = THREAD_ZOMBIE;
    if (live_threads != 0)
        live_threads--;
    if (current->joiner != NULL && current->joiner->state == THREAD_BLOCKED)
        rq_insert(current->joiner);
    __asm__ volatile ("int $0x81" ::: "memory");
    for (;;)
        __asm__ volatile ("cli; hlt");
}

int sched_handle_user_fault(void)
{
    if (started && timer_available && current != &main_thread &&
        current != &idle_thread && current->user_mode)
        (void)sched_exit_current(NULL);
    return 0;                   /* main-user fault keeps legacy process exit */
}

int sched_handle_sys_exit(uint32_t code)
{
    if (started && timer_available && current != &main_thread &&
        current != &idle_thread && current->user_mode)
        (void)sched_exit_current((void *)(uintptr_t)code);
    return 0;                   /* main process resumes the original kernel */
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
    (void)sched_exit_current(NULL);
    for (;;)
        __asm__ volatile ("cli; hlt");
}
