#include <pthread.h>
#include <unistd.h>
#include "kernel/syscall.h"

static volatile uint32_t counts[2];
static volatile uint32_t total;
static volatile uint32_t detached_done;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void *detached_worker(void *arg)
{
    (void)arg;
    detached_done = 1;
    return NULL;
}

static void *worker(void *arg)
{
    uint32_t id = (uint32_t)(uintptr_t)arg;
    if (pthread_self() == 0)
        return (void *)(uintptr_t)0xFFFFFFFFu;
    for (uint32_t i = 0; i < 1000; i++) {
        counts[id]++;
        if (pthread_mutex_lock(&lock) != 0)
            return (void *)(uintptr_t)0xFFFFFFFFu;
        total++;
        pthread_mutex_unlock(&lock);
        if ((i & 63u) == 0)
            (void)pthread_yield();
    }
    return (void *)(uintptr_t)(id + 10);
}

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    counts[0] = counts[1] = total = 0;
    pthread_t a, b;
    if (pthread_create(&a, NULL, worker, (void *)(uintptr_t)0) != 0 ||
        pthread_create(&b, NULL, worker, (void *)(uintptr_t)1) != 0)
        return 1;

    void *ra = NULL, *rb = NULL;
    if (pthread_join(a, &ra) != 0 || pthread_join(b, &rb) != 0)
        return 2;
    if (ra != (void *)(uintptr_t)10 || rb != (void *)(uintptr_t)11 ||
        counts[0] != 1000 || counts[1] != 1000 || total != 2000)
        return 3;

    detached_done = 0;
    pthread_attr_t attr;
    pthread_t detached;
    if (pthread_attr_init(&attr) != 0 ||
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED) != 0 ||
        pthread_create(&detached, &attr, detached_worker, NULL) != 0 ||
        pthread_attr_destroy(&attr) != 0)
        return 4;
    for (uint32_t i = 0; i < 10000 && !detached_done; i++)
        (void)pthread_yield();
    if (!detached_done)
        return 5;
    for (uint32_t i = 0; i < 8; i++)
        (void)pthread_yield();

    int status = 0;
    if (getpid() != 1 || fork() != -1 || errno != ENOSYS ||
        waitpid(1, &status, 0) != -1 || errno != ENOSYS)
        return 6;

    sys_kprint("pthread create/join/yield and process API checks passed\n");
    return 0;
}
