#ifndef _UNISTD_H
#define _UNISTD_H

#include <stdint.h>
#include <errno.h>
#include "kernel/syscall.h"

typedef int32_t pid_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;

static inline uid_t getuid(void)
{ return (uid_t)sys_getuid(); }
static inline gid_t getgid(void)
{ return (gid_t)sys_getgid(); }

/* errno follows the usual POSIX convention for process APIs. fork/waitpid
 * remain unavailable even though the shell can launch isolated ELF jobs. */
static inline pid_t fork(void)
{
    int32_t rc = sys_fork();
    if (rc < 0) { errno = -rc; return -1; }
    return (pid_t)rc;
}

static inline int execve(const char *path, char *const argv[],
                         char *const envp[])
{
    int32_t rc = sys_execve(path, argv, envp);
    if (rc < 0) { errno = -rc; return -1; }
    return rc; /* successful exec replaces the current image */
}

static inline int execv(const char *path, char *const argv[])
{ return execve(path, argv, 0); }

static inline pid_t waitpid(pid_t pid, int *status, int options)
{
    int32_t rc = sys_waitpid(pid, status, options);
    if (rc < 0) { errno = -rc; return -1; }
    return (pid_t)rc;
}

static inline pid_t getpid(void)
{ return (pid_t)sys_getpid(); }

static inline void _exit(int status)
{ sys_kexit(status); }

#endif
