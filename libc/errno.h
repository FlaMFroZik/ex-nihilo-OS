#ifndef _ERRNO_H
#define _ERRNO_H

/* Small per-image errno cell; each user ELF is currently built from one TU. */
static inline int *__errno_location(void)
{
    static int value;
    return &value;
}
#define errno (*__errno_location())

#define EPERM       1
#define ENOENT      2
#define ESRCH       3
#define EINTR       4
#define EIO         5
#define E2BIG       7
#define ENOEXEC     8
#define EBADF       9
#define ECHILD     10
#define EAGAIN     11
#define ENOMEM     12
#define EACCES     13
#define EFAULT     14
#define EBUSY      16
#define EEXIST     17
#define EINVAL     22
#define EDEADLK    35
#define ENOSYS     38
#define ENOTSUP    95

#endif
