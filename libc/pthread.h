#ifndef _PTHREAD_H
#define _PTHREAD_H

#include <stdint.h>
#include <stddef.h>
#include <errno.h>
#include "kernel/syscall.h"

typedef uint32_t pthread_t;
typedef void *(*pthread_start_routine_t)(void *);

typedef struct {
    uint32_t detach_state;
    uint32_t reserved;
} pthread_attr_t;

#define PTHREAD_CREATE_JOINABLE 0
#define PTHREAD_CREATE_DETACHED 1
#define PTHREAD_ATTR_INITIALIZER { PTHREAD_CREATE_JOINABLE, 0 }

static inline int pthread_attr_init(pthread_attr_t *attr)
{
    if (!attr) return EINVAL;
    attr->detach_state = PTHREAD_CREATE_JOINABLE;
    attr->reserved = 0;
    return 0;
}

static inline int pthread_attr_destroy(pthread_attr_t *attr)
{ return attr ? 0 : EINVAL; }

static inline int pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
    if (!attr || (state != PTHREAD_CREATE_JOINABLE &&
                  state != PTHREAD_CREATE_DETACHED))
        return EINVAL;
    attr->detach_state = (uint32_t)state;
    return 0;
}

static inline int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                                 pthread_start_routine_t start, void *arg)
{
    if (!thread || !start || (attr && (attr->reserved != 0 ||
        attr->detach_state > PTHREAD_CREATE_DETACHED)))
        return EINVAL;
    uint32_t id = 0;
    int32_t rc = sys_pthread_create(&id, start, arg,
                                    attr ? (int)attr->detach_state : 0);
    return rc < 0 ? -rc : (rc == 0 ? (*thread = id, 0) : rc);
}

static inline int pthread_join(pthread_t thread, void **retval)
{
    int32_t rc = sys_pthread_join(thread, retval);
    return rc < 0 ? -rc : rc;
}

static inline int pthread_detach(pthread_t thread)
{
    int32_t rc = sys_pthread_detach(thread);
    return rc < 0 ? -rc : rc;
}

static inline pthread_t pthread_self(void)
{ return (pthread_t)sys_pthread_self(); }

static inline int pthread_equal(pthread_t a, pthread_t b)
{ return a == b; }

static inline int pthread_yield(void)
{ return (int)sys_pthread_yield(); }

static inline int pthread_attr_getdetachstate(const pthread_attr_t *attr,
                                               int *state)
{
    if (!attr || !state || attr->detach_state > PTHREAD_CREATE_DETACHED)
        return EINVAL;
    *state = (int)attr->detach_state;
    return 0;
}

/* Single-core POSIX-style mutex. Lock contention yields to the CFS run queue. */
typedef struct { volatile uint32_t locked; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER { 0 }

static inline int pthread_mutex_init(pthread_mutex_t *mutex, const void *attr)
{
    if (!mutex || attr) return EINVAL;
    mutex->locked = 0;
    return 0;
}

static inline int pthread_mutex_destroy(pthread_mutex_t *mutex)
{
    if (!mutex) return EINVAL;
    return mutex->locked ? EBUSY : 0;
}

static inline int pthread_mutex_trylock(pthread_mutex_t *mutex)
{
    if (!mutex) return EINVAL;
    return __sync_lock_test_and_set(&mutex->locked, 1) ? EBUSY : 0;
}

static inline int pthread_mutex_lock(pthread_mutex_t *mutex)
{
    if (!mutex) return EINVAL;
    while (__sync_lock_test_and_set(&mutex->locked, 1))
        (void)pthread_yield();
    return 0;
}

static inline int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
    if (!mutex) return EINVAL;
    __sync_lock_release(&mutex->locked);
    return 0;
}

static inline void pthread_exit(void *retval)
{
    (void)sys_pthread_exit(retval);
    /* The main thread is the process leader: fallback to process exit. */
    sys_kexit(0);
}

#endif
