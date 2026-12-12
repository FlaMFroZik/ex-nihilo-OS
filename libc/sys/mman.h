#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

#include <stdint.h>
#include "libc/stddef.h"
#include "kernel/syscall.h"

#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define MAP_SHARED 0x1
#define MAP_FAILED ((void *)(intptr_t)-1)

/* This kernel currently supports mmap only for the framebuffer fd, with
 * MAP_SHARED, offset zero, and read/write access. The GUI server must register
 * itself before mapping /dev/fb0. */
static int _gui_mmap_fd = -1;
static inline void *mmap(void *addr, size_t length, int prot, int flags,
                         int fd, uint32_t offset)
{
    if (addr != 0 || flags != MAP_SHARED || offset != 0)
        return MAP_FAILED;
    void *mapping = sys_kmmap_fb(fd, (uint32_t)length, (uint32_t)prot);
    if (mapping != MAP_FAILED) _gui_mmap_fd = fd;
    return mapping;
}

static inline int munmap(void *addr, size_t length)
{
    (void)addr;
    (void)length;
    if (_gui_mmap_fd < 0) return -1;
    int rc = sys_kmunmap_fb(_gui_mmap_fd);
    _gui_mmap_fd = -1;
    return rc;
}

#endif
