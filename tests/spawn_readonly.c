#include "kernel/syscall.h"

int prog_main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    sys_kprint("readonly\n");

    /* ELF PT_LOAD text/rodata is mapped User but not writable. */
    volatile char *read_only = (volatile char *)"must stay read-only";
    *read_only = 'M';
    return 9; /* reaching this means the RO page protection failed */
}
