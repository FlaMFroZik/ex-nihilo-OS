#include "kernel/syscall.h"

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    /* Kernel text is Supervisor-only; passing it as an input pointer must
     * be rejected by the syscall boundary, not fault inside Ring 0. */
    if (sys_kprint((const char *)0x10000) != -22)
        return 1;
    if (sys_kread(0, (void *)0x10000, 4) != -22)
        return 2;

    /* Read-only user pages are valid inputs, never kernel output buffers. */
    if (sys_kread(0, (void *)"read-only", 1) != -22)
        return 3;

    /* Raw physical allocator operations must not be available to Ring 3. */
    if (syscall5(SYS_KALLOC, 0, 0, 0, 0, 0) != -1)
        return 4;
    if (syscall5(SYS_KFREE, 0x10000, 0, 0, 0, 0) != -1)
        return 5;

    sys_kprint("memory syscall checks passed\n");
    return 0;
}
